/**
 * @file PluginHostMain.cpp
 * @brief 通用插件宿主进程入口
 *
 * 用法：dcp_PluginHost <listen_endpoint> <startup_notify_fd> <model_dir> <library>
 *
 * 位置参数（由 PluginProcessLauncher 或 Docker entrypoint 传入）：
 *   argv[1] = listen_endpoint  监听地址（如 0.0.0.0:8721）
 *   argv[2] = startup_notify_fd 启动通知管道写端 fd（-1 表示不需要通知）
 *   argv[3] = model_dir        插件根目录（含 plugin.yaml 或 model_info.json）
 *   argv[4] = library          插件 IPlugin 工厂 .so 路径
 *
 * 自注册（Docker 容器模式）：
 *   从 dcp.yaml 读取 standalone.port，向该地址的 ModelRegistryService 注册。
 *   dcp.yaml 由容器编排层挂载（如 /opt/dcp/conf/dcp.yaml），PluginConstants.h
 *   中定义的候选路径会按优先级依次尝试。
 *
 * 流程：
 * 1. 解析位置参数，双模式加载 PluginManifest
 * 2. dlopen library .so，通过 DCPCreatePlugin 构造 IPlugin 实例
 * 3. 校验 pluginId 一致性，创建 PluginHostService 注册到 brpc Server
 * 4. 动态端口绑定 → 通知父进程
 * 5. 若 dcp.yaml 可用：初始快速重试 RegisterModel RPC（最多 5 次）
 *    若失败则启动后台线程持续重试（指数退避 1s→60s），直到成功或进程退出
 * 6. 阻塞服务
 */

#include <dlfcn.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include "compat/FilesystemCompat.h"
#include <fstream>
#include <sstream>
#include <string>
#include <thread>

#include <nlohmann/json.hpp>

#include <brpc/channel.h>
#include <brpc/controller.h>
#include <brpc/server.h>
#include <yaml-cpp/yaml.h>

#include "PluginHostService.h"
#include "plugin/BenchmarkCatalog.h"
#include "plugin/IPlugin.h"
#include "plugin/PluginConstants.h"
#include "plugin/PluginMainHelper.h"
#include "plugin/PluginManifest.h"
#include "plugin/PluginUtils.h"
#include "plugin_registry.pb.h"
#include "utils/log.h"

namespace {

/**
 * @brief 从指定目录加载 PluginManifest，支持双模式：
 *        A) plugin.yaml 存在 → LoadPluginManifest()
 *        B) model_info.json 存在 → BuildManifestFromModelJson()
 *
 * @param manifestPath 插件根目录
 * @param library      插件 .so 路径（模式 B 时需要）
 * @param[out] manifest 加载的 manifest
 * @param[out] error    错误信息
 * @return true 成功，false 失败
 */
bool LoadManifestFromPath(const std::string& manifestPath,
                          const std::string& library,
                          dcp::PluginManifest* manifest,
                          std::string* error) {
    INFOLOG("[PluginHost] LoadManifestFromPath: manifestPath=%s library=%s",
            manifestPath.c_str(), library.c_str());

    std::string yamlPath = manifestPath + "/plugin.yaml";
    if (dcp::fs::exists(yamlPath)) {
        // 模式 A：plugin.yaml 存在（source-built 插件，向后兼容）
        INFOLOG("[PluginHost] Mode A: loading from plugin.yaml at %s", yamlPath.c_str());
        bool ok = dcp::LoadPluginManifest(manifestPath, manifest, error);
        // 诊断：Mode A 解析出口的调用约定值。若生产声明 cstr 但此处为 string_ref，
        // 说明 plugin.yaml 中 calc_func_signature 未被解析（字段缺失/拼写/类型错误）。
        INFOLOG("[PluginHost] Mode A result=%d: calcFuncSignature=%d (%s) calcFunctionName=%s envScriptPath=%s",
                static_cast<int>(ok),
                static_cast<int>(manifest->calcFuncSignature),
                (manifest->calcFuncSignature == dcp::CalcFuncSignature::kCstr) ? "cstr" : "string_ref",
                manifest->calcFunctionName.c_str(), manifest->envScriptPath.c_str());
        return ok;
    }

    if (dcp::fs::exists(manifestPath + "/model_info.json")) {
        // 模式 B：无 plugin.yaml，从 model_info.json 构建（外部 ZIP 插件）
        INFOLOG("[PluginHost] Mode B: building from model_info.json");
        if (!dcp::BuildManifestFromModelJson(manifestPath, manifest, error)) {
            return false;
        }
        // libraryPath 指向算法 .so（GenericDylibPlugin::Initialize 优先使用此字段）
        // library 参数（generic wrapper .so）由 LoadAndInitPlugin 直接使用，不走 libraryPath
        if (!manifest->library.empty()) {
            manifest->libraryPath = manifestPath + "/lib/" + manifest->library;
        } else {
            manifest->libraryPath = library;
        }
        manifest->hasLibrary = true;
        // 解析 env_script 绝对路径（可选）：嵌入式运行时插件声明，GenericDylibPlugin
        // 在 dlopen 算法 .so 之前 source 该脚本注入进程级环境变量。
        // 文件缺失不阻断加载（向后兼容），仅告警并在 Initialize 时跳过注入。
        if (!manifest->envScript.empty()) {
            manifest->envScriptPath = manifestPath + "/" + manifest->envScript;
            if (!dcp::fs::exists(manifest->envScriptPath)) {
                WARNLOG("[PluginHost] env_script not found, env injection skipped: %s",
                        manifest->envScriptPath.c_str());
                manifest->envScriptPath.clear();
            } else {
                INFOLOG("[PluginHost] env_script resolution: env_script=%s -> envScriptPath=%s",
                        manifest->envScript.c_str(), manifest->envScriptPath.c_str());
            }
        }
        INFOLOG("[PluginHost] Built manifest from model_info.json: pluginId=%s algorithms=%zu libraryPath=%s library=%s",
                manifest->pluginId.c_str(), manifest->algorithms.size(),
                manifest->libraryPath.c_str(), manifest->library.c_str());
        // 诊断：Mode B 解析出口的调用约定值
        INFOLOG("[PluginHost] Mode B result: calcFuncSignature=%d (%s) calcFunctionName=%s envScriptPath=%s",
                static_cast<int>(manifest->calcFuncSignature),
                (manifest->calcFuncSignature == dcp::CalcFuncSignature::kCstr) ? "cstr" : "string_ref",
                manifest->calcFunctionName.c_str(), manifest->envScriptPath.c_str());
        return true;
    }

    *error = "No plugin.yaml or model_info.json found in " + manifestPath;
    return false;
}

/**
 * @brief dlopen 插件 .so 并调用 DCPCreatePlugin 构造 IPlugin 实例
 *
 * @param library 插件 .so 路径
 * @param manifest 插件 manifest
 * @return IPlugin 的 unique_ptr（使用 DestroyPluginFunc deleter），失败返回 nullptr
 */
dcp::IPlugin* LoadAndInitPlugin(
    const std::string& library,
    const dcp::PluginManifest& manifest,
    dcp::DestroyPluginFunc* outDestroyFn) {

    INFOLOG("[PluginHost] LoadAndInitPlugin: library=%s pluginId=%s pluginBaseDir=%s",
            library.c_str(), manifest.pluginId.c_str(), manifest.pluginBaseDir.c_str());
    INFOLOG("[PluginHost]   manifest.library=%s manifest.libraryPath=%s",
            manifest.library.c_str(), manifest.libraryPath.c_str());
    // 诊断：进入 LoadAndInitPlugin 时 manifest 的调用约定值。
    // 若此处已是 string_ref 但生产环境声明了 cstr，说明 LoadManifestFromPath 解析阶段已丢失。
    INFOLOG("[PluginHost]   manifest.calcFuncSignature=%d (%s) calcFunctionName=%s envScriptPath=%s",
            static_cast<int>(manifest.calcFuncSignature),
            (manifest.calcFuncSignature == dcp::CalcFuncSignature::kCstr) ? "cstr" : "string_ref",
            manifest.calcFunctionName.c_str(), manifest.envScriptPath.c_str());

    void* handle = dlopen(library.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!handle) {
        ERRLOG("[PluginHost] dlopen failed: %s", dlerror());
        return nullptr;
    }

    auto createFn = reinterpret_cast<dcp::CreatePluginFunc>(dlsym(handle, "DCPCreatePlugin"));
    if (!createFn) {
        ERRLOG("[PluginHost] dlsym DCPCreatePlugin failed: %s", dlerror());
        dlclose(handle);
        return nullptr;
    }

    auto destroyFn = reinterpret_cast<dcp::DestroyPluginFunc>(dlsym(handle, "DCPDestroyPlugin"));
    if (!destroyFn) {
        ERRLOG("[PluginHost] dlsym DCPDestroyPlugin failed: %s", dlerror());
        dlclose(handle);
        return nullptr;
    }

    // 诊断：传入 DCPCreatePlugin 前最后确认调用约定值（manifest 经值传递进入 GenericDylibPlugin）
    INFOLOG("[PluginHost] before DCPCreatePlugin: calcFuncSignature=%d (%s)",
            static_cast<int>(manifest.calcFuncSignature),
            (manifest.calcFuncSignature == dcp::CalcFuncSignature::kCstr) ? "cstr" : "string_ref");
    dcp::IPlugin* pluginPtr = createFn(&manifest);
    if (!pluginPtr) {
        ERRLOG("[PluginHost] DCPCreatePlugin returned nullptr");
        dlclose(handle);
        return nullptr;
    }

    int initRc = pluginPtr->Initialize();
    if (initRc != 0) {
        ERRLOG("[PluginHost] plugin Initialize failed: rc=%d", initRc);
        destroyFn(pluginPtr);
        dlclose(handle);
        return nullptr;
    }

    *outDestroyFn = destroyFn;
    return pluginPtr;
}

// ===== 自注册数据结构（在 main() 返回前保持有效） =====

/**
 * @brief PluginHost 自注册所需的上下文，传递给后台重试线程
 */
struct RegistrationContext {
    std::string pluginId;
    std::string normalizedModelInfoJson;
    dcp::standalone::v1::RegisterModelRequest regReq;
    std::string workerEndpoint;
};

/**
 * @brief 查找 catalog JSON 文件
 *
 * 从 dcp.yaml 的 plugin.catalog_path 读取文件名（如 "PROPOGATION.json"），
 * 相对路径以 dcp.yaml 所在目录为基准（即 /opt/dcp/conf/）。
 * 支持绝对路径（向后兼容）。
 *
 * @param configPath   dcp.yaml 路径
 * @param manifestPath 插件根目录（保留参数，供未来扩展）
 * @return catalog JSON 路径，未找到返回空字符串
 */
std::string FindCatalogFile(const std::string& configPath,
                            const std::string& /*manifestPath*/) {
    try {
        YAML::Node config = YAML::LoadFile(configPath);
        if (config["plugin"] && config["plugin"]["catalog_path"]) {
            std::string catalogPath = config["plugin"]["catalog_path"].as<std::string>();
            if (catalogPath.empty()) return "";

            // 相对路径：以 dcp.yaml 所在目录为基准
            if (catalogPath[0] != '/') {
                std::string configDir =
                    dcp::fs::path(configPath).parent_path().string();
                catalogPath = configDir + "/" + catalogPath;
            }

            if (dcp::fs::exists(catalogPath)) {
                INFOLOG("[PluginHost] Using catalog: %s", catalogPath.c_str());
                return catalogPath;
            }
            WARNLOG("[PluginHost] catalog not found: %s", catalogPath.c_str());
        }
    } catch (const YAML::Exception&) {
        // 配置解析失败，静默跳过
    }
    return "";
}

/**
 * @brief 准备自注册所需的上下文数据
 *
 * 读取 model_info.json、计算 pluginId、解析 dcp.yaml，
 * 匹配 catalog id，构造 RegisterModelRequest。失败返回 nullptr。
 *
 * @param manifestPath  插件根目录
 * @param manifest      已加载的 PluginManifest
 * @param actualPort    插件监听端口
 * @return 准备好的上下文，失败返回 nullptr
 */
std::unique_ptr<RegistrationContext> PrepareRegistrationContext(
    const std::string& manifestPath,
    const dcp::PluginManifest& manifest,
    int actualPort) {

    // 查找 dcp.yaml（按 kDcpConfigPaths 定义的优先级）
    std::string configPath;
    for (const auto* path : dcp::kDcpConfigPaths) {
        if (dcp::fs::exists(path)) {
            configPath = path;
            break;
        }
    }

    if (configPath.empty()) {
        return nullptr;
    }

    try {
        YAML::Node config = YAML::LoadFile(configPath);
        int workerPort = 0;

        if (config["standalone"] && config["standalone"]["port"]) {
            workerPort = config["standalone"]["port"].as<int>();
        }

        if (workerPort <= 0) {
            return nullptr;
        }

        std::string workerEndpoint = "127.0.0.1:" + std::to_string(workerPort);
        std::string modelInfoPath = manifestPath + "/model_info.json";

        INFOLOG("[PluginHost] Worker endpoint from %s: %s", configPath.c_str(),
                workerEndpoint.c_str());

        // 读取 model_info.json
        std::ifstream ifs(modelInfoPath);
        if (!ifs.is_open()) {
            ERRLOG("[PluginHost] Failed to open model_info.json: %s", modelInfoPath.c_str());
            return nullptr;
        }

        std::ostringstream oss;
        oss << ifs.rdbuf();
        std::string rawContent = oss.str();

        // 解析为 JSON object 并归一化
        nlohmann::json modelInfoJson;
        try {
            modelInfoJson = nlohmann::json::parse(rawContent);
        } catch (const std::exception& e) {
            ERRLOG("[PluginHost] Failed to parse model_info.json: %s", e.what());
            return nullptr;
        }
        std::string normalizedJson = modelInfoJson.dump();

        // 计算 pluginId = SHA256(raw)[:12]
        std::string pluginId = dcp::ComputeModelId(rawContent);

        // 匹配 catalog id（PluginHost 本地完成，无需等到注册到 Worker）
        int catalogId = -1;
        std::string catalogPath = FindCatalogFile(configPath, manifestPath);
        if (!catalogPath.empty()) {
            dcp::BenchmarkCatalog catalog;
            if (dcp::ParseBenchmarkCatalog(catalogPath, &catalog)) {
                catalogId = dcp::MatchSingleModel(catalog, normalizedJson);
                if (catalogId >= 0) {
                    INFOLOG("[PluginHost] Catalog matched: plugin_id=%s → id=%d"
                            " (catalog=%s)",
                            pluginId.c_str(), catalogId, catalog.sourceFile.c_str());
                } else {
                    DBGLOG("[PluginHost] No catalog match for plugin_id=%s"
                           " in %s",
                           pluginId.c_str(), catalog.sourceFile.c_str());
                }
            }
        } else {
            DBGLOG("[PluginHost] No catalog JSON found, id will be -1"
                   " for plugin_id=%s",
                   pluginId.c_str());
        }

        auto ctx = dcp::make_unique<RegistrationContext>();
        ctx->pluginId = pluginId;
        ctx->normalizedModelInfoJson = normalizedJson;
        ctx->workerEndpoint = workerEndpoint;

        ctx->regReq.set_plugin_id(pluginId);
        ctx->regReq.set_model_version(manifest.pluginVersion);
        ctx->regReq.set_port(actualPort);
        ctx->regReq.set_model_info(normalizedJson);
        ctx->regReq.set_id(catalogId);
        for (const auto& algo : manifest.algorithms) {
            ctx->regReq.add_functions(algo);
        }

        return ctx;

    } catch (const YAML::Exception& e) {
        WARNLOG("[PluginHost] Failed to parse %s: %s, skipping auto-registration",
                configPath.c_str(), e.what());
        return nullptr;
    }
}

/**
 * @brief 执行一次 RegisterModel RPC 到 Worker
 *
 * @return true 注册成功
 */
bool DoRegisterToWorker(const RegistrationContext& ctx) {
    brpc::Channel regChannel;
    brpc::ChannelOptions regOpts;
    regOpts.protocol = dcp::kPluginProtocol;
    regOpts.connect_timeout_ms = dcp::kPluginConnectTimeoutMs;
    regOpts.timeout_ms = dcp::kPluginConnectTimeoutMs;
    regOpts.max_retry = 2;

    if (regChannel.Init(ctx.workerEndpoint.c_str(), &regOpts) != 0) {
        return false;
    }

    dcp::standalone::v1::ModelRegistryService_Stub stub(&regChannel);
    dcp::standalone::v1::RegisterModelResponse regResp;
    brpc::Controller regCntl;

    // 单次注册（后台重试循环控制重试间隔，此处不做内部重试）
    regCntl.set_timeout_ms(dcp::kPluginRegistrationRpcTimeoutMs);
    stub.RegisterModel(&regCntl, &ctx.regReq, &regResp, nullptr);

    return !regCntl.Failed() && regResp.code() == 0;
}

/**
 * @brief 尝试从 dcp.yaml 自注册到 Worker（初始启动时）
 *
 * 快速重试 kPluginRegistrationRetryCount 次，覆盖 Worker 稍后才就绪的场景（通常 <15s）。
 *
 * @return true 注册成功
 */
bool TryAutoRegisterToWorker(const RegistrationContext& ctx) {
    for (int attempt = 0; attempt < dcp::kPluginRegistrationRetryCount; ++attempt) {
        if (DoRegisterToWorker(ctx)) {
            INFOLOG("[PluginHost] Registered with Worker: model_id=%s port=%d",
                    ctx.pluginId.c_str(), ctx.regReq.port());
            return true;
        }
    }
    ERRLOG("[PluginHost] Initial registration failed after %d attempts"
           " (worker not ready), will retry in background",
           dcp::kPluginRegistrationRetryCount);
    return false;
}

/**
 * @brief 后台持续重试注册（指数退避）
 *
 * 当 PluginHost 在 Worker/Standalone 之前启动时，初始注册会失败。
 * 此函数在独立线程中持续重试，直到成功或进程退出。
 *
 * 退避策略：从 1s 开始，每次翻倍，上限 60s。
 *
 * @param ctx       注册上下文
 * @param stopFlag  外部停止标志（进程退出时设置）
 */
void BackgroundRegisterToWorker(const RegistrationContext& ctx,
                                 const std::atomic<bool>& stopFlag) {
    int backoffMs = 1000;  // 初始 1s
    constexpr int kMaxBackoffMs = 60000;  // 上限 60s

    INFOLOG("[PluginHost] Starting background registration retry for model_id=%s",
            ctx.pluginId.c_str());

    while (!stopFlag.load(std::memory_order_relaxed)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(backoffMs));

        if (stopFlag.load(std::memory_order_relaxed)) {
            break;
        }

        if (DoRegisterToWorker(ctx)) {
            INFOLOG("[PluginHost] Background registration succeeded:"
                    " model_id=%s port=%d",
                    ctx.pluginId.c_str(), ctx.regReq.port());
            return;
        }

        // 指数退避
        backoffMs = std::min(backoffMs * 2, kMaxBackoffMs);
    }
}

}  // namespace

int main(int argc, char* argv[]) {
    // 参数格式: <listen_endpoint> <startup_notify_fd> <manifest_path> <library>
    if (argc < 5) {
        ERRLOG("[PluginHost] Usage: %s <listen_endpoint> <startup_notify_fd>"
               " <manifest_path> <library>",
               argc > 0 ? argv[0] : "dcp_PluginHost");
        return 1;
    }

    std::string listenEndpoint = argv[1];
    int startupNotifyFd = std::stoi(argv[2]);
    std::string manifestPath = argv[3];
    std::string library = argv[4];

    if (library.empty()) {
        ERRLOG("[PluginHost] library is required");
        return 1;
    }

    if (manifestPath.empty()) {
        ERRLOG("[PluginHost] manifest_path is required");
        return 1;
    }

    // 1. 加载 PluginManifest（支持 plugin.yaml / model_info.json 双模式）
    dcp::PluginManifest manifest;
    std::string error;
    if (!LoadManifestFromPath(manifestPath, library, &manifest, &error)) {
        ERRLOG("[PluginHost] Failed to load manifest from %s: %s",
               manifestPath.c_str(), error.c_str());
        return 1;
    }

    // 2. dlopen .so 并构造/初始化 IPlugin
    dcp::DestroyPluginFunc destroyFn = nullptr;
    dcp::IPlugin* pluginPtr = LoadAndInitPlugin(library, manifest, &destroyFn);
    if (!pluginPtr) {
        return 1;
    }
    std::unique_ptr<dcp::IPlugin, dcp::DestroyPluginFunc> plugin(pluginPtr, destroyFn);

    // 3. 校验 IPlugin 返回的 manifest 与 plugin.yaml 的一致性
    const dcp::PluginManifest& runtimeManifest = plugin->GetManifest();
    if (runtimeManifest.pluginId != manifest.pluginId) {
        ERRLOG("[PluginHost] plugin_id mismatch: manifest=%s, runtime=%s",
               manifest.pluginId.c_str(), runtimeManifest.pluginId.c_str());
        return 1;
    }

    // 4. 创建服务、启动 brpc Server、通知父进程
    dcp::PluginHostService service(std::move(plugin), runtimeManifest);
    int actualPort = 0;

    // 先创建临时 server 对象来获取实际端口（server 在 StartServerAndNotify 内部 RunUntilAskedToQuit）
    brpc::Server server;
    if (server.AddService(&service, brpc::SERVER_DOESNT_OWN_SERVICE) != 0) {
        ERRLOG("[PluginHost] Failed to add service");
        return 1;
    }

    brpc::ServerOptions options;
    options.idle_timeout_sec = -1;

    dcp::StartServerOptions startOpts;
    startOpts.server = &server;
    startOpts.listenEndpoint = listenEndpoint;
    startOpts.options = options;

    std::string actualEndpoint;
    if (!dcp::StartServerWithRetry(startOpts, &actualEndpoint)) {
        ERRLOG("[PluginHost] Failed to start server on %s", listenEndpoint.c_str());
        return 1;
    }

    // 通知父进程实际监听地址
    if (startupNotifyFd >= 0) {
        const auto addr = server.listen_address();
        const std::string endpoint = "127.0.0.1:" + std::to_string(addr.port);
        const std::string message = endpoint + "\n";
        if (write(startupNotifyFd, message.data(), message.size()) < 0) {
            ERRLOG("[PluginHost] Failed to report endpoint via fd %d", startupNotifyFd);
            return 1;
        }
        close(startupNotifyFd);
    }

    actualPort = server.listen_address().port;

    INFOLOG("[PluginHost] Plugin %s v%s listening on %s", runtimeManifest.pluginId.c_str(),
            runtimeManifest.pluginVersion.c_str(), actualEndpoint.c_str());

    // 5. 自注册到 Worker（Docker 容器模式）
    auto regCtx = PrepareRegistrationContext(manifestPath, runtimeManifest, actualPort);
    if (regCtx) {
        // 5a. 初始快速重试（Worker 可能稍后才就绪，覆盖 <15s 场景）
        if (!TryAutoRegisterToWorker(*regCtx)) {
            // 5b. 初始注册失败 → 启动后台持续重试（覆盖 PluginHost 先于 Worker 启动的场景）
            std::atomic<bool> stopFlag{false};
            std::thread bgThread(BackgroundRegisterToWorker,
                                 std::move(*regCtx), std::ref(stopFlag));
            bgThread.detach();

            // 进程退出时通知后台线程停止（虽然 detach 线程随进程退出自动清理，
            // 但显式通知可以避免退出期间的连接尝试日志噪音）
            // stopFlag 在 RunUntilAskedToQuit 返回前设置
            server.RunUntilAskedToQuit();
            stopFlag.store(true, std::memory_order_relaxed);
            // 给后台线程一个短暂的窗口检查 stopFlag（detach 后无法 join）
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        } else {
            // 初始注册成功，无需后台重试
            server.RunUntilAskedToQuit();
        }
    } else {
        // 无 dcp.yaml 或配置不完整，跳过自注册
        INFOLOG("[PluginHost] No dcp.yaml found or incomplete config,"
                " skipping auto-registration");
        server.RunUntilAskedToQuit();
    }

    return 0;
}
