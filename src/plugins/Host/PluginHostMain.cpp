/**
 * @file PluginHostMain.cpp
 * @brief 框架插件宿主进程入口（dcp_plugin_host）
 *
 * 用法：dcp_plugin_host <listen_endpoint> <startup_notify_fd> <plugin_dir> <library>
 *
 * 位置参数（由启动脚本或 Docker entrypoint 传入）：
 *   argv[1] = listen_endpoint   监听地址（如 0.0.0.0:8721）
 *   argv[2] = startup_notify_fd 启动通知管道写端 fd（-1 表示不需要通知）
 *   argv[3] = plugin_dir        插件包根目录（含 plugin.yaml 或 model_info.json）
 *   argv[4] = library           IPlugin 工厂 .so 路径
 *
 * 通用宿主（路线 A）：对 ZIP 机制一无所知。
 *   - 模式 A（plugin.yaml）：LoadPluginManifest 加载完整 manifest（源码构建插件）
 *   - 模式 B（model_info.json，无 plugin.yaml）：仅建最小 manifest（pluginBaseDir + library），
 *     model_manager.so 在 Initialize() 里读 model_info.json 填充 pluginId(SHA256)/catalog/modelInfoJson
 *   - 注册：字段全部取自 plugin->GetManifest()，发通用 RegisterModel RPC
 *
 * 流程：
 * 1. 解析位置参数，按模式加载 manifest
 * 2. dlopen library .so，通过 DCPCreatePlugin 构造 IPlugin 实例
 * 3. 取 runtimeManifest = GetManifest()（模式 B 由 model_manager.so 填充）
 * 4. 创建 PluginHostService 注册到 brpc Server
 * 5. 动态端口绑定 → 通知父进程
 * 6. 自注册到 Worker（初始快速重试，失败则后台指数退避重试）
 * 7. 阻塞服务
 */

#include <dlfcn.h>
#include <memory>
#include <unistd.h>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <sstream>
#include <string>
#include <thread>
#include <brpc/channel.h>
#include <brpc/controller.h>
#include <brpc/server.h>
#include <yaml-cpp/yaml.h>
#include "PluginHostService.h"
#include "plugins/IPlugin.h"
#include "plugins/PluginConstants.h"
#include "HostMainHelper.h"
#include "PluginManifestLoader.h"
#include "plugin_registry.pb.h"
#include "Config/AppConfig.h"
#include "Log/Log.h"
#include "Log/LogConfig.h"

namespace fs = std::filesystem;

namespace {

/**
 * @brief 从指定目录加载 PluginManifest，支持双模式：
 *        A) plugin.yaml 存在 → LoadPluginManifest()（源码构建插件，完整 manifest）
 *        B) model_info.json 存在 → 最小 manifest（仅 pluginBaseDir + library），
 *           其余字段由 model_manager.so 在 Initialize() 填充
 */
bool LoadManifestFromPath(const std::string& manifestPath,
                          const std::string& library,
                          dcp::PluginManifest* manifest,
                          std::string* error) {
    INFOLOG("[PluginHost] LoadManifestFromPath: manifestPath=%s library=%s",
            manifestPath.c_str(), library.c_str());

    std::string yamlPath = manifestPath + "/plugin.yaml";
    if (fs::exists(yamlPath)) {
        // 模式 A：plugin.yaml 存在（源码构建插件）
        INFOLOG("[PluginHost] Mode A: loading from plugin.yaml at %s", yamlPath.c_str());
        return dcp::LoadPluginManifest(manifestPath, manifest, error);
    }

    if (fs::exists(manifestPath + "/model_info.json")) {
        // 模式 B：ZIP 插件，仅建最小 manifest，model_manager.so 在 Initialize 填充
        INFOLOG("[PluginHost] Mode B: ZIP plugin, minimal manifest (model_manager.so fills in Initialize)");
        std::error_code ec;
        manifest->pluginBaseDir = fs::canonical(manifestPath, ec).string();
        if (ec) {
            manifest->pluginBaseDir = fs::absolute(manifestPath).string();
        }
        manifest->library = library;
        manifest->hasLibrary = true;
        return true;
    }

    *error = "No plugin.yaml or model_info.json found in " + manifestPath;
    return false;
}

/**
 * @brief dlopen 插件 .so 并调用 DCPCreatePlugin 构造 IPlugin 实例
 */
dcp::IPlugin* LoadAndInitPlugin(
    const std::string& library,
    const dcp::PluginManifest& manifest,
    dcp::DestroyPluginFunc* outDestroyFn) {

    INFOLOG("[PluginHost] LoadAndInitPlugin: library=%s pluginBaseDir=%s",
            library.c_str(), manifest.pluginBaseDir.c_str());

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

struct RegistrationContext {
    std::string pluginId;
    dcp::worker::v1::RegisterModelRequest regReq;
    std::string workerEndpoint;
};

/**
 * @brief 准备自注册上下文：字段全部取自 runtimeManifest（GetManifest）
 *
 * 通用注册：不读 model_info.json、不算 SHA256、不匹配 catalog。
 * ZIP 插件的这些字段由 model_manager.so 在 Initialize 填入 manifest；
 * 源码插件由 plugin.yaml 提供（modelInfoJson 空、catalogId -1）。
 */
std::unique_ptr<RegistrationContext> PrepareRegistrationContext(
    const dcp::PluginManifest& runtimeManifest,
    int actualPort) {

    // 查找 dcp.yaml（按 kDcpConfigPaths 定义的优先级）取 standalone.port
    std::string configPath;
    for (const auto* path : dcp::kDcpConfigPaths) {
        if (fs::exists(path)) {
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
        INFOLOG("[PluginHost] Worker endpoint from %s: %s", configPath.c_str(),
                workerEndpoint.c_str());

        auto ctx = std::make_unique<RegistrationContext>();
        ctx->pluginId = runtimeManifest.pluginId;
        ctx->workerEndpoint = workerEndpoint;

        ctx->regReq.set_plugin_id(runtimeManifest.pluginId);
        ctx->regReq.set_model_version(runtimeManifest.pluginVersion);
        ctx->regReq.set_port(actualPort);
        ctx->regReq.set_model_info(runtimeManifest.modelInfoJson);
        ctx->regReq.set_id(runtimeManifest.catalogId);
        for (const auto& algo : runtimeManifest.algorithms) {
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
 */
bool DoRegisterToWorker(const RegistrationContext& ctx) {
    brpc::Channel regChannel;
    brpc::ChannelOptions regOpts;
    regOpts.protocol = dcp::kBrpcProtocol;
    regOpts.connect_timeout_ms = dcp::kPluginConnectTimeoutMs;
    regOpts.timeout_ms = dcp::kPluginConnectTimeoutMs;
    regOpts.max_retry = 2;

    if (regChannel.Init(ctx.workerEndpoint.c_str(), &regOpts) != 0) {
        return false;
    }

    dcp::worker::v1::ModelRegistryService_Stub stub(&regChannel);
    dcp::worker::v1::RegisterModelResponse regResp;
    brpc::Controller regCntl;

    regCntl.set_timeout_ms(dcp::kPluginRegistrationRpcTimeoutMs);
    stub.RegisterModel(&regCntl, &ctx.regReq, &regResp, nullptr);

    return !regCntl.Failed() && regResp.code() == 0;
}

/**
 * @brief 初始快速重试注册（Worker 可能稍后才就绪）
 */
bool TryAutoRegisterToWorker(const RegistrationContext& ctx) {
    for (int attempt = 0; attempt < dcp::kPluginRegistrationRetryCount; ++attempt) {
        if (DoRegisterToWorker(ctx)) {
            INFOLOG("[PluginHost] Registered with Worker: plugin_id=%s port=%d",
                    ctx.pluginId.c_str(), ctx.regReq.port());
            return true;
        }
    }
    ERRLOG("[PluginHost] Initial registration failed after %d attempts, will retry in background",
           dcp::kPluginRegistrationRetryCount);
    return false;
}

/**
 * @brief 后台持续重试注册（指数退避 1s→60s）
 */
void BackgroundRegisterToWorker(const RegistrationContext& ctx,
                                 const std::atomic<bool>& stopFlag) {
    int backoffMs = 1000;
    constexpr int kMaxBackoffMs = 60000;

    INFOLOG("[PluginHost] Starting background registration retry for plugin_id=%s",
            ctx.pluginId.c_str());

    while (!stopFlag.load(std::memory_order_relaxed)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(backoffMs));

        if (stopFlag.load(std::memory_order_relaxed)) {
            break;
        }

        if (DoRegisterToWorker(ctx)) {
            INFOLOG("[PluginHost] Background registration succeeded: plugin_id=%s port=%d",
                    ctx.pluginId.c_str(), ctx.regReq.port());
            return;
        }

        backoffMs = std::min(backoffMs * 2, kMaxBackoffMs);
    }
}

}  // namespace

int main(int argc, char* argv[]) {
    if (argc < 5) {
        ERRLOG("[PluginHost] Usage: %s <listen_endpoint> <startup_notify_fd> <plugin_dir> <library>",
               argc > 0 ? argv[0] : "dcp_plugin_host");
        return 1;
    }

    std::string listenEndpoint = argv[1];
    int startupNotifyFd = std::stoi(argv[2]);
    std::string manifestPath = argv[3];
    std::string library = argv[4];

    // 初始化日志：读 dcp.yaml 的 logging 段，写 ./logs/plugin_host.log
    dcp::AppConfig appConfig;
    for (const auto* cfgPath : dcp::kDcpConfigPaths) {
        if (fs::exists(cfgPath)) {
            appConfig.LoadFromFile(cfgPath);
            break;
        }
    }
    dcp::log::Init(appConfig.logging, "./logs/plugin_host.log");

    if (library.empty()) {
        ERRLOG("[PluginHost] library is required");
        return 1;
    }
    if (manifestPath.empty()) {
        ERRLOG("[PluginHost] plugin_dir is required");
        return 1;
    }

    // 1. 加载 manifest（模式 A 完整 / 模式 B 最小）
    dcp::PluginManifest manifest;
    std::string error;
    if (!LoadManifestFromPath(manifestPath, library, &manifest, &error)) {
        ERRLOG("[PluginHost] Failed to load manifest from %s: %s",
               manifestPath.c_str(), error.c_str());
        return 1;
    }

    // 2. dlopen .so 并构造/初始化 IPlugin（模式 B 下 model_manager.so 在此填充 manifest）
    dcp::DestroyPluginFunc destroyFn = nullptr;
    dcp::IPlugin* pluginPtr = LoadAndInitPlugin(library, manifest, &destroyFn);
    if (!pluginPtr) {
        return 1;
    }
    std::unique_ptr<dcp::IPlugin, dcp::DestroyPluginFunc> plugin(pluginPtr, destroyFn);

    // 3. 取 runtimeManifest（Initialize 后；模式 B 含 model_manager.so 填充的 ZIP 字段）
    const dcp::PluginManifest& runtimeManifest = plugin->GetManifest();

    // 一致性校验：仅当加载 manifest 的 pluginId 非空时校验（模式 B 最小 manifest 跳过）
    if (!manifest.pluginId.empty() && runtimeManifest.pluginId != manifest.pluginId) {
        ERRLOG("[PluginHost] plugin_id mismatch: manifest=%s, runtime=%s",
               manifest.pluginId.c_str(), runtimeManifest.pluginId.c_str());
        return 1;
    }

    // 4. 创建服务、启动 brpc Server、通知父进程
    dcp::PluginHostService service(std::move(plugin), runtimeManifest);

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
    if (!dcp::StartServer(startOpts, &actualEndpoint)) {
        ERRLOG("[PluginHost] Failed to start server on %s", listenEndpoint.c_str());
        return 1;
    }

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

    int actualPort = server.listen_address().port;
    INFOLOG("[PluginHost] Plugin %s v%s listening on %s",
            runtimeManifest.pluginId.c_str(),
            runtimeManifest.pluginVersion.c_str(), actualEndpoint.c_str());

    // brpc 的 RunUntilAskedToQuit 默认仅处理 SIGINT；为 SIGTERM 接入同一优雅退出路径
    std::signal(SIGTERM, [](int) { brpc::AskToQuit(); });

    // 5. 自注册到 Worker
    auto regCtx = PrepareRegistrationContext(runtimeManifest, actualPort);
    if (regCtx) {
        if (!TryAutoRegisterToWorker(*regCtx)) {
            std::atomic<bool> stopFlag{false};
            std::thread bgThread(BackgroundRegisterToWorker,
                                 std::move(*regCtx), std::ref(stopFlag));
            bgThread.detach();
            server.RunUntilAskedToQuit();
            stopFlag.store(true, std::memory_order_relaxed);
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        } else {
            server.RunUntilAskedToQuit();
        }
    } else {
        INFOLOG("[PluginHost] No dcp.yaml found or incomplete config, skipping auto-registration");
        server.RunUntilAskedToQuit();
    }

    dcp::log::Shutdown();
    return 0;
}
