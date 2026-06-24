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
#include <array>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <unordered_set>
#include <vector>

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

    // 注入嵌入式运行时环境（如嵌入式 Python 的 PYTHONHOME/PYTHONPATH 等）。
    // 必须在 dlopen 算法 .so 之前完成：算法 .so 内嵌的 env_helper 在解释器初始化时
    // 通过 getenv 读取这些变量。生产环境每插件运行在独立 PluginHost 进程，setenv 天然隔离。
    if (!m_manifest.envScriptPath.empty()) {
        InjectRuntimeEnv();
    }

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

int GenericDylibPlugin::InjectRuntimeEnv() {
    const std::string& scriptPath = m_manifest.envScriptPath;
    if (scriptPath.empty()) {
        return kPluginErrorOk;
    }

    // 托管变量白名单：仅这些变量允许被脚本注入/清退，避免污染宿主进程其它环境变量。
    // export 集：脚本 export 的变量；unset 集：脚本 unset 的变量。
    // 注意：setenv 是进程级全局，同进程加载多个嵌入式运行时插件会互相覆盖（CPython 为进程单例）。
    // 生产环境每插件独立 PluginHost 进程，无此问题；standalone 旧路径同进程需留意。TODO
    static const std::unordered_set<std::string> kManagedVars = {
        "PYTHONHOME", "PYTHONPATH", "PYTHONNOUSERSITE", "LD_LIBRARY_PATH",
        "PYTHONIOENCODING", "LC_ALL", "LANG",
        "PYTHONUSERBASE", "PYTHONDONTWRITEBYTECODE", "PYENV_VERSION",
        "VIRTUAL_ENV", "CONDA_DEFAULT_ENV", "CONDA_PREFIX",
    };

    // 起子进程 source 脚本后 dump 全量环境（NUL 分隔），捕获到 stdout。
    // source 自身输出重定向到 /dev/null，仅 env -0 输出进入管道。
    std::string cmd = "bash -c 'source \"" + scriptPath + "\" >/dev/null 2>&1; env -0'";
    FILE* pipe = popen(cmd.c_str(), "r");
    if (pipe == nullptr) {
        ERRLOG("[GenericDylibPlugin] InjectRuntimeEnv: popen failed: %s", strerror(errno));
        return kPluginErrorAlgorithmRuntime;
    }

    // 读取全部输出
    std::string output;
    std::array<char, 4096> buffer{};
    while (true) {
        size_t n = fread(buffer.data(), 1, buffer.size(), pipe);
        if (n == 0) {
            break;
        }
        output.append(buffer.data(), n);
    }
    int status = pclose(pipe);
    if (status != 0) {
        WARNLOG("[GenericDylibPlugin] InjectRuntimeEnv: source script exited non-zero: %s (status=%d)",
                scriptPath.c_str(), status);
        // 仍尝试应用已捕获的环境，source 可能因 env -0 之外的原因报错但变量已导出
    }

    // 解析 NUL 分隔的 KEY=VALUE，仅处理白名单变量
    std::unordered_set<std::string> seenInDump;
    size_t start = 0;
    while (start < output.size()) {
        size_t end = output.find('\0', start);
        if (end == std::string::npos) {
            end = output.size();
        }
        std::string entry = output.substr(start, end - start);
        start = (end < output.size()) ? end + 1 : output.size();

        size_t eq = entry.find('=');
        if (eq == std::string::npos) {
            continue;
        }
        std::string key = entry.substr(0, eq);
        std::string value = entry.substr(eq + 1);
        if (kManagedVars.count(key) == 0) {
            continue;
        }
        seenInDump.insert(key);
        setenv(key.c_str(), value.c_str(), 1);
        INFOLOG("[GenericDylibPlugin] InjectRuntimeEnv: setenv %s=%s", key.c_str(), value.c_str());
    }

    // 白名单中未出现在 dump 的变量：脚本已 unset，对当前进程同样 unsetenv
    for (const auto& key : kManagedVars) {
        if (seenInDump.count(key) == 0 && getenv(key.c_str()) != nullptr) {
            unsetenv(key.c_str());
            INFOLOG("[GenericDylibPlugin] InjectRuntimeEnv: unsetenv %s", key.c_str());
        }
    }

    return kPluginErrorOk;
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
