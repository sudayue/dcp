/**
 * @file GenericDylibPlugin.cpp
 * @brief 通用动态库插件 — 通过 PluginManifest 自举，dlopen/dlsym 算法 .so
 *
 * 运行时流程：
 *   构造 → 接收调用方传入的 PluginManifest（零 I/O）
 *   Initialize → dlopen 算法 .so → dlsym 入口函数（函数名从 manifest.calcFunctionName 获取）
 *   Execute → 调用入口函数(input_json) → output_json
 *   析构 → dlclose
 */

#include "GenericDylibPlugin.h"

#include <dlfcn.h>
#include "compat/FilesystemCompat.h"
#include <cstdlib>
#include <cstring>
#include <fstream>

#include "plugin/DylibLoader.h"
#include "plugin/PluginConstants.h"
#include "utils/log.h"

namespace dcp {

// ===== GenericDylibPlugin 实现 =====

GenericDylibPlugin::GenericDylibPlugin(const PluginManifest& manifest)
    : m_manifest(manifest) {}

GenericDylibPlugin::~GenericDylibPlugin() {
    if (m_dlHandle) {
        dlclose(m_dlHandle);
        m_dlHandle = nullptr;
    }
}

const PluginManifest& GenericDylibPlugin::GetManifest() const {
    return m_manifest;
}

int GenericDylibPlugin::Initialize() {
    if (m_initialized) return kPluginErrorOk;

    // 构建算法库绝对路径：
    //   优先使用 LoadPluginManifest 已解析的 libraryPath（含 fs::exists 校验），
    //   回退到手动拼接 pluginBaseDir/lib/<library>（兼容直接构造 manifest 的场景）
    std::string libPath;
    if (!m_manifest.libraryPath.empty()) {
        libPath = m_manifest.libraryPath;
        INFOLOG("[GenericDylibPlugin] Using manifest.libraryPath: %s", libPath.c_str());
    } else if (!m_manifest.library.empty() && m_manifest.library[0] == '/') {
        libPath = m_manifest.library;
        INFOLOG("[GenericDylibPlugin] library is absolute path, using directly: %s", libPath.c_str());
    } else {
        libPath = m_manifest.pluginBaseDir + "/lib/" + m_manifest.library;
        INFOLOG("[GenericDylibPlugin] library is relative, resolved to: %s", libPath.c_str());
    }

    INFOLOG("[GenericDylibPlugin] Initialize: pluginId=%s pluginBaseDir=%s library=%s libraryPath=%s calcFunctionName=%s",
            m_manifest.pluginId.c_str(),
            m_manifest.pluginBaseDir.c_str(),
            m_manifest.library.c_str(),
            m_manifest.libraryPath.c_str(),
            m_manifest.calcFunctionName.c_str());

    // dlopen 算法库（经由 DylibLoader 获得前置诊断 + 崩溃捕获能力）
    m_dlHandle = DylibLoader::SafeDlopen(libPath, RTLD_NOW | RTLD_LOCAL);
    if (!m_dlHandle) {
        ERRLOG("[GenericDylibPlugin] SafeDlopen failed: %s (%s)", libPath.c_str(), dlerror());
        return kPluginErrorAlgorithmRuntime;
    }

    // dlsym 算法入口函数（函数名来自 PluginManifest，调用方已从 plugin.yaml 或 model_info.json 解析）
    if (m_manifest.calcFunctionName.empty()) {
        ERRLOG("[GenericDylibPlugin] calcFunctionName not set in manifest");
        dlclose(m_dlHandle);
        m_dlHandle = nullptr;
        return kPluginErrorAlgorithmRuntime;
    }

    {
        void* sym = dlsym(m_dlHandle, m_manifest.calcFunctionName.c_str());
        if (!sym) {
            ERRLOG("[GenericDylibPlugin] dlsym failed: %s (%s)",
                   m_manifest.calcFunctionName.c_str(), dlerror());
            dlclose(m_dlHandle);
            m_dlHandle = nullptr;
            return kPluginErrorAlgorithmRuntime;
        }

        m_activeSignature = m_manifest.calcFuncSignature;
        switch (m_activeSignature) {
            case CalcFuncSignature::kCstr:
                m_calcFuncCstr = reinterpret_cast<decltype(m_calcFuncCstr)>(sym);
                INFOLOG("[GenericDylibPlugin] Using cstr calling convention for %s",
                        m_manifest.calcFunctionName.c_str());
                break;
            case CalcFuncSignature::kStringRef:
            default:
                m_calcFuncStringRef = reinterpret_cast<decltype(m_calcFuncStringRef)>(sym);
                INFOLOG("[GenericDylibPlugin] Using string_ref calling convention (default) for %s",
                        m_manifest.calcFunctionName.c_str());
                break;
        }
    }

    m_initialized = true;
    return kPluginErrorOk;
}

int GenericDylibPlugin::Execute(const ExecutionContext& ctx, ExecutionResult* result) {
    INFOLOG("Enter Execute");
    if (!result) {
        ERRLOG("Execute: null result pointer");
        return kPluginErrorMissingParam;
    }
    if (!m_initialized || !IsHealthy()) {
        result->code = kPluginErrorAlgorithmRuntime;
        result->message = "plugin not initialized";
        INFOLOG("[GenericDylibPlugin] Execute called before initialization");
        return kPluginErrorAlgorithmRuntime;
    }

    // 校验算法名
    bool algoValid = false;
    for (const auto& algo : m_manifest.algorithms) {
        if (algo == ctx.algorithm) { algoValid = true; break; }
    }
    if (!algoValid) {
        result->code = kPluginErrorUnknownAlgorithm;
        result->message = "unknown algorithm: " + ctx.algorithm;
        ERRLOG("[GenericDylibPlugin] unknown algorithm: %s", ctx.algorithm.c_str());
        return kPluginErrorUnknownAlgorithm;
    }

    if (ctx.payloadJson.empty()) {
        result->code = kPluginErrorMissingParam;
        result->message = "payload_json is required";
        ERRLOG("[GenericDylibPlugin] missing payload_json");
        return kPluginErrorMissingParam;
    }

    INFOLOG("[GenericDylibPlugin] Execute: algorithm=%s request_id=%s payload_len=%zu payload_head=%.200s",
            ctx.algorithm.c_str(), ctx.requestId.c_str(), ctx.payloadJson.size(), ctx.payloadJson.c_str());

    // 调试：将 payload 写入临时文件（按 requestId 隔离，方便排查外部 .so 解析错误）
    {
        std::string debugDir = "./dcp_debug";
        std::error_code ec;
        fs::create_directories(debugDir, ec);
        if (!ec) {
            std::string debugPath = debugDir + "/" + ctx.requestId + "_payload.json";
            std::ofstream ofs(debugPath, std::ios::binary | std::ios::trunc);
            if (ofs.is_open()) {
                ofs.write(ctx.payloadJson.data(), static_cast<std::streamsize>(ctx.payloadJson.size()));
                ofs.close();
                INFOLOG("[GenericDylibPlugin] debug payload written: %s", debugPath.c_str());
            }
        }
    }

    std::string output;
    try {
        int rc = CallCalcFunc(ctx.payloadJson, output);
        if (rc != 0) {
            result->code = kPluginErrorAlgorithmRuntime;
            result->message = "algorithm returned error code " + std::to_string(rc);
            ERRLOG("[GenericDylibPlugin] algorithm returned error: rc=%d algorithm=%s",
                   rc, ctx.algorithm.c_str());
            return kPluginErrorAlgorithmRuntime;
        }
    } catch (const std::exception& e) {
        ERRLOG("[GenericDylibPlugin] computation failed: %s, algorithm=%s payload_len=%zu",
               e.what(), ctx.algorithm.c_str(), ctx.payloadJson.size());
        result->code = kPluginErrorAlgorithmRuntime;
        result->message = std::string("computation failed: ") + e.what();
        return kPluginErrorAlgorithmRuntime;
    } catch (...) {
        ERRLOG("[GenericDylibPlugin] computation failed: unknown exception, algorithm=%s payload_len=%zu",
               ctx.algorithm.c_str(), ctx.payloadJson.size());
        result->code = kPluginErrorAlgorithmRuntime;
        result->message = "computation failed: unknown exception";
        return kPluginErrorAlgorithmRuntime;
    }

    result->code = kPluginErrorOk;
    result->message = "ok";
    result->result = std::move(output);
    INFOLOG("[GenericDylibPlugin] Execute succeeded: algorithm=%s output_len=%zu output_head=%.200s",
            ctx.algorithm.c_str(), result->result.size(), result->result.c_str());
    return kPluginErrorOk;
}

bool GenericDylibPlugin::IsHealthy() const {
    if (!m_initialized) return false;
    switch (m_activeSignature) {
        case CalcFuncSignature::kCstr:
            return m_calcFuncCstr != nullptr;
        case CalcFuncSignature::kStringRef:
        default:
            return m_calcFuncStringRef != nullptr;
    }
}

int GenericDylibPlugin::CallCalcFunc(const std::string& input, std::string& output) {
    switch (m_activeSignature) {
        case CalcFuncSignature::kCstr: {
            char* rawOutput = nullptr;
            int rc = m_calcFuncCstr(input.c_str(), &rawOutput);
            // 无论成功/失败，算法已分配的缓冲区都必须释放，避免错误路径泄漏。
            // 注意：调用方以宿主 malloc 语义 free，因此算法必须用与宿主一致的分配器
            // （见头文件 cstr 约定注释）。
            if (rawOutput != nullptr) {
                if (rc == 0) {
                    output.assign(rawOutput);
                }
                free(rawOutput);
            }
            return rc;
        }
        case CalcFuncSignature::kStringRef:
        default:
            return m_calcFuncStringRef(input, output);
    }
}

}  // namespace dcp

// ===== C ABI 工厂 =====

extern "C" {

dcp::IPlugin* DCPCreatePlugin(const dcp::PluginManifest* manifest) {
    if (!manifest || manifest->pluginBaseDir.empty()) {
        ERRLOG("DCPCreatePlugin: null manifest or empty pluginBaseDir");
        return nullptr;
    }
    return new dcp::GenericDylibPlugin(*manifest);
}

void DCPDestroyPlugin(dcp::IPlugin* plugin) {
    delete plugin;
}

}  // extern "C"
