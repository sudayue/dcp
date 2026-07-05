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
#include <filesystem>
#include <array>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <unordered_set>
#include <vector>
#include <nlohmann/json.hpp>
#include "catalog.h"
#include "DylibLoader.h"
#include "model_id.h"
#include "model_info.h"
#include "plugin/PluginConstants.h"
#include "loader_log.h"

namespace fs = std::filesystem;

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

    INFOLOG("[GenericDylibPlugin] Initialize: pluginBaseDir=%s", m_manifest.pluginBaseDir.c_str());

    // 1. 读取 model_info.json，构建 manifest 字段（ZIP 机制归 model_manager）
    const std::string modelInfoPath = m_manifest.pluginBaseDir + "/model_info.json";
    std::ifstream ifs(modelInfoPath);
    if (!ifs.is_open()) {
        ERRLOG("[GenericDylibPlugin] Failed to open model_info.json: %s", modelInfoPath.c_str());
        return kPluginErrorAlgorithmRuntime;
    }
    std::ostringstream oss;
    oss << ifs.rdbuf();
    const std::string rawContent = oss.str();

    nlohmann::json modelInfoJson;
    try {
        modelInfoJson = nlohmann::json::parse(rawContent);
    } catch (const std::exception& e) {
        ERRLOG("[GenericDylibPlugin] Failed to parse model_info.json: %s", e.what());
        return kPluginErrorAlgorithmRuntime;
    }
    const std::string normalizedJson = modelInfoJson.dump();

    std::string parseErr;
    if (!BuildManifestFromModelJson(modelInfoJson, &m_manifest, &parseErr)) {
        ERRLOG("[GenericDylibPlugin] BuildManifestFromModelJson failed: %s", parseErr.c_str());
        return kPluginErrorAlgorithmRuntime;
    }

    // 2. plugin_id = SHA256(model_info.json)（Handshake 与注册统一用此 id）
    m_manifest.pluginId = ComputeModelId(rawContent);
    m_manifest.modelInfoJson = normalizedJson;

    // 3. catalog id 匹配（从 dcp.yaml 读 catalog_path）
    m_manifest.catalogId = -1;
    std::string configPath;
    for (const auto* path : dcp::kDcpConfigPaths) {
        if (fs::exists(path)) { configPath = path; break; }
    }
    if (!configPath.empty()) {
        const std::string catalogPath = dcp::FindCatalogFile(configPath);
        if (!catalogPath.empty()) {
            dcp::BenchmarkCatalog catalog;
            if (dcp::ParseBenchmarkCatalog(catalogPath, &catalog)) {
                m_manifest.catalogId = dcp::MatchSingleModel(catalog, normalizedJson);
                if (m_manifest.catalogId >= 0) {
                    INFOLOG("[GenericDylibPlugin] Catalog matched: plugin_id=%s -> id=%d (catalog=%s)",
                            m_manifest.pluginId.c_str(), m_manifest.catalogId, catalog.sourceFile.c_str());
                }
            }
        }
    }

    // 4. 算法 .so 绝对路径（model_info.json 的 dynamic_link_lib_name → pluginBaseDir/lib/<name>）
    if (!m_manifest.library.empty()) {
        m_manifest.libraryPath = m_manifest.pluginBaseDir + "/lib/" + m_manifest.library;
    }
    m_manifest.hasLibrary = !m_manifest.libraryPath.empty();

    // 5. env_script 解析（可选）：嵌入式运行时插件声明，dlopen 算法 .so 前 source 注入环境
    if (!m_manifest.envScript.empty()) {
        m_manifest.envScriptPath = m_manifest.pluginBaseDir + "/" + m_manifest.envScript;
        if (!fs::exists(m_manifest.envScriptPath)) {
            WARNLOG("[GenericDylibPlugin] env_script not found, env injection skipped: %s",
                    m_manifest.envScriptPath.c_str());
            m_manifest.envScriptPath.clear();
        }
    }

    INFOLOG("[GenericDylibPlugin] manifest: pluginId=%s algorithms=%zu library=%s libraryPath=%s calcFunctionName=%s catalogId=%d",
            m_manifest.pluginId.c_str(), m_manifest.algorithms.size(),
            m_manifest.library.c_str(), m_manifest.libraryPath.c_str(),
            m_manifest.calcFunctionName.c_str(), m_manifest.catalogId);

    const std::string libPath = m_manifest.libraryPath;
    if (libPath.empty()) {
        ERRLOG("[GenericDylibPlugin] algorithm library path is empty");
        return kPluginErrorAlgorithmRuntime;
    }

    // 6. 注入嵌入式运行时环境（dlopen 算法 .so 之前）
    if (!m_manifest.envScriptPath.empty()) {
        InjectRuntimeEnv();
    }

    // 7. dlopen 算法库（经由 DylibLoader 获得前置诊断 + 崩溃捕获能力）
    m_dlHandle = DylibLoader::SafeDlopen(libPath, RTLD_NOW | RTLD_LOCAL);
    if (!m_dlHandle) {
        ERRLOG("[GenericDylibPlugin] SafeDlopen failed: %s (%s)", libPath.c_str(), dlerror());
        return kPluginErrorAlgorithmRuntime;
    }

    // 8. dlsym 算法入口函数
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
        INFOLOG("[GenericDylibPlugin] dlsym OK: func=%s sym=%p libPath=%s",
                m_manifest.calcFunctionName.c_str(), sym, libPath.c_str());

        m_activeSignature = m_manifest.calcFuncSignature;
        const char* sigName = (m_activeSignature == CalcFuncSignature::kCstr) ? "cstr" : "string_ref";
        INFOLOG("[GenericDylibPlugin] calling convention: active=%s (manifest.calcFuncSignature=%d) "
                "library=%s calcFunctionName=%s",
                sigName, static_cast<int>(m_manifest.calcFuncSignature),
                m_manifest.library.c_str(), m_manifest.calcFunctionName.c_str());
        switch (m_activeSignature) {
            case CalcFuncSignature::kCstr:
                m_calcFuncCstr = reinterpret_cast<decltype(m_calcFuncCstr)>(sym);
                INFOLOG("[GenericDylibPlugin] Using cstr calling convention for %s, funcPtr=%p",
                        m_manifest.calcFunctionName.c_str(), reinterpret_cast<void*>(m_calcFuncCstr));
                break;
            case CalcFuncSignature::kStringRef:
            default:
                m_calcFuncStringRef = reinterpret_cast<decltype(m_calcFuncStringRef)>(sym);
                INFOLOG("[GenericDylibPlugin] Using string_ref calling convention (default) for %s, funcPtr=%p",
                        m_manifest.calcFunctionName.c_str(), reinterpret_cast<void*>(m_calcFuncStringRef));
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
    INFOLOG("[GenericDylibPlugin] CallCalcFunc: signature=%s input_len=%zu input_head=%.200s",
            (m_activeSignature == CalcFuncSignature::kCstr) ? "cstr" : "string_ref",
            input.size(), input.c_str());

    switch (m_activeSignature) {
        case CalcFuncSignature::kCstr: {
            // cstr 约定诊断：记录入参指针、调用前 rawOutput 初值、返回码、输出指针与长度，
            // 用于生产环境定位 char* 函数插件调用失败（rc!=0 / 输出为空 / 崩溃）。
            const char* inputPtr = input.c_str();
            char* rawOutput = nullptr;
            INFOLOG("[GenericDylibPlugin] cstr call: funcPtr=%p inputPtr=%p inputLen=%zu "
                    "rawOutputBefore=%p",
                    reinterpret_cast<void*>(m_calcFuncCstr),
                    const_cast<void*>(static_cast<const void*>(inputPtr)),
                    input.size(), reinterpret_cast<void*>(rawOutput));

            int rc = m_calcFuncCstr(inputPtr, &rawOutput);
            size_t outLen = (rawOutput != nullptr) ? strlen(rawOutput) : 0;
            INFOLOG("[GenericDylibPlugin] cstr return: rc=%d rawOutput=%p outLen=%zu out_head=%.200s",
                    rc, reinterpret_cast<void*>(rawOutput), outLen,
                    (rawOutput != nullptr) ? rawOutput : "(null)");

            // 无论成功/失败，算法已分配的缓冲区都必须释放，避免错误路径泄漏。
            // 注意：调用方以宿主 malloc 语义 free，因此算法必须用与宿主一致的分配器
            // （见头文件 cstr 约定注释）。
            if (rawOutput != nullptr) {
                if (rc == 0) {
                    output.assign(rawOutput);
                }
                free(rawOutput);
                INFOLOG("[GenericDylibPlugin] cstr buffer freed: rawOutput=%p assigned=%s",
                        reinterpret_cast<void*>(rawOutput), (rc == 0) ? "yes" : "no");
            } else if (rc == 0) {
                WARNLOG("[GenericDylibPlugin] cstr rc=0 but rawOutput is null (algorithm did not allocate output)");
            }
            return rc;
        }
        case CalcFuncSignature::kStringRef:
        default: {
            int rc = m_calcFuncStringRef(input, output);
            INFOLOG("[GenericDylibPlugin] string_ref return: rc=%d output_len=%zu output_head=%.200s",
                    rc, output.size(), output.c_str());
            return rc;
        }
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
//
// 注意：此处手写 DCPCreatePlugin/DCPDestroyPlugin 而非使用 IPlugin.h 中的
// DCP_EXPORT_PLUGIN 宏。原因是 GenericDylibPlugin 构造时需要在 Initialize() 中
// 额外 dlopen 算法 .so 并注入运行环境，宏生成的标准工厂不足以覆盖此逻辑，
// 因此这里显式 new 返回 GenericDylibPlugin 实例。BellhopPlugin 等无此需求的
// 插件可直接使用 DCP_EXPORT_PLUGIN 宏。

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
