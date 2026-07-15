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
 * 仅处理 IPlugin 模型插件（plugin.yaml + IPlugin .so）。
 * ZIP 算法包由 dcp_model_manager 专属处理。
 *
 * 流程：
 * 1. 解析位置参数，加载 plugin.yaml → PluginManifest
 * 2. dlopen IPlugin .so，通过 DCPCreatePlugin 构造实例
 * 3. 取 runtimeManifest = GetManifest()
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
#include <cstdint>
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
#include "PluginManifestLoader.h"
#include "plugin_registry.pb.h"
#include "Config/AppConfig.h"
#include "Log/Log.h"
#include "Log/LogConfig.h"
#include "Uuid/Uuid.h"

namespace fs = std::filesystem;

namespace {

/**
 * @brief 从 plugin.yaml 加载 PluginManifest
 */
bool LoadManifestFromPath(const std::string& manifestPath,
                          const std::string& /*library*/,
                          dcp::PluginManifest* manifest,
                          std::string* error) {
    return dcp::LoadPluginManifest(manifestPath, manifest, error);
}

/**
 * @brief dlopen 插件 .so 并调用 DCPCreatePlugin 构造 IPlugin 实例
 */
dcp::IPlugin* LoadAndInitPlugin(
    const std::string& library,
    const dcp::PluginManifest& manifest,
    dcp::DestroyPluginFunc* outDestroyFn) {

    INFOLOG("library=%s pluginBaseDir=%s", library.c_str(), manifest.pluginBaseDir.c_str());

    void* handle = dlopen(library.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!handle) {
        ERRLOG("dlopen failed: %s", dlerror());
        return nullptr;
    }

    auto createFn = reinterpret_cast<dcp::CreatePluginFunc>(dlsym(handle, "DCPCreatePlugin"));
    if (!createFn) {
        ERRLOG("dlsym DCPCreatePlugin failed: %s", dlerror());
        dlclose(handle);
        return nullptr;
    }

    auto destroyFn = reinterpret_cast<dcp::DestroyPluginFunc>(dlsym(handle, "DCPDestroyPlugin"));
    if (!destroyFn) {
        ERRLOG("dlsym DCPDestroyPlugin failed: %s", dlerror());
        dlclose(handle);
        return nullptr;
    }

    dcp::IPlugin* pluginPtr = createFn(&manifest);
    if (!pluginPtr) {
        ERRLOG("DCPCreatePlugin returned nullptr");
        dlclose(handle);
        return nullptr;
    }

    int initRc = pluginPtr->Initialize();
    if (initRc != 0) {
        ERRLOG("plugin Initialize failed: rc=%d", initRc);
        destroyFn(pluginPtr);
        dlclose(handle);
        return nullptr;
    }

    *outDestroyFn = destroyFn;
    return pluginPtr;
}

// ===== 自注册数据结构（在 main() 返回前保持有效） =====

struct RegistrationContext
{
    std::string pluginId;
    std::string instanceId;
    dcp::worker::v1::RegisterModelRequest regReq;
    std::string workerEndpoint;
    std::uint64_t generation = 0;
    std::string leaseToken;
};

/**
 * @brief 准备自注册上下文：字段全部取自 runtimeManifest
 */
std::unique_ptr<RegistrationContext> PrepareRegistrationContext(const dcp::PluginManifest& runtimeManifest,
                                                                int actualPort)
{
    // 查找 dcp.yaml 取 standalone.port
    static const char* kDcpConfigPaths[] = {"./Config/dcp.yaml", "/opt/dcp/conf/dcp.yaml"};
    std::string configPath;
    for (const auto* path : kDcpConfigPaths) {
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
        INFOLOG("Worker endpoint from %s: %s", configPath.c_str(), workerEndpoint.c_str());

        auto ctx = std::make_unique<RegistrationContext>();
        ctx->pluginId = runtimeManifest.pluginId;
        ctx->instanceId = dcp::GenerateUuidV4();
        ctx->workerEndpoint = workerEndpoint;

        ctx->regReq.set_plugin_id(runtimeManifest.pluginId);
        ctx->regReq.set_model_version(runtimeManifest.pluginVersion);
        ctx->regReq.set_port(actualPort);
        ctx->regReq.set_instance_id(ctx->instanceId);
        ctx->regReq.set_advertised_endpoint("127.0.0.1:" + std::to_string(actualPort));
        ctx->regReq.set_metadata_digest(runtimeManifest.pluginId);
        ctx->regReq.set_id(-1);
        ctx->regReq.set_type("host");
        for (const auto& algo : runtimeManifest.algorithms) {
            ctx->regReq.add_functions(algo);
        }

        return ctx;
    } catch (const YAML::Exception& e) {
        WARNLOG("Failed to parse %s: %s, skipping auto-registration", configPath.c_str(), e.what());
        return nullptr;
    }
}

/**
 * @brief 执行一次 RegisterModel RPC 到 Worker
 */
bool DoRegisterToWorker(RegistrationContext& ctx)
{
    brpc::Channel regChannel;
    brpc::ChannelOptions regOpts;
    regOpts.protocol = dcp::kBrpcProtocol;
    regOpts.connect_timeout_ms = dcp::kPluginConnectTimeoutMs;
    regOpts.timeout_ms = dcp::kPluginConnectTimeoutMs;
    regOpts.max_retry = 2;

    if (regChannel.Init(ctx.workerEndpoint.c_str(), &regOpts) != 0) {
        ERRLOG("Failed to initialize registration channel for %s", ctx.workerEndpoint.c_str());
        return false;
    }

    dcp::worker::v1::ModelRegistryService_Stub stub(&regChannel);
    dcp::worker::v1::RegisterModelResponse regResp;
    brpc::Controller regCntl;

    regCntl.set_timeout_ms(dcp::kPluginRegistrationRpcTimeoutMs);
    stub.RegisterModel(&regCntl, &ctx.regReq, &regResp, nullptr);

    if (regCntl.Failed() || regResp.code() != 0) {
        return false;
    }
    ctx.generation = regResp.generation();
    ctx.leaseToken = regResp.lease_token();
    return true;
}

/**
 * @brief 初始快速重试注册（Worker 可能稍后才就绪）
 */
bool TryAutoRegisterToWorker(RegistrationContext& ctx)
{
    for (int attempt = 0; attempt < dcp::kPluginRegistrationRetryCount; ++attempt) {
        if (DoRegisterToWorker(ctx)) {
            INFOLOG("Registered with Worker: plugin_id=%s port=%d", ctx.pluginId.c_str(), ctx.regReq.port());
            return true;
        }
    }
    ERRLOG("Initial registration failed after %d attempts, will retry in background",
           dcp::kPluginRegistrationRetryCount);
    return false;
}

/**
 * @brief 使用当前实例身份执行条件注销
 */
bool DoUnregisterFromWorker(const RegistrationContext& ctx)
{
    if (ctx.generation == 0 || ctx.leaseToken.empty()) {
        return false;
    }

    brpc::Channel channel;
    brpc::ChannelOptions options;
    options.protocol = dcp::kBrpcProtocol;
    options.connect_timeout_ms = dcp::kPluginConnectTimeoutMs;
    options.timeout_ms = dcp::kPluginConnectTimeoutMs;
    options.max_retry = 0;
    if (channel.Init(ctx.workerEndpoint.c_str(), &options) != 0) {
        return false;
    }

    dcp::worker::v1::ModelRegistryService_Stub stub(&channel);
    dcp::worker::v1::UnregisterModelRequest request;
    request.set_plugin_id(ctx.pluginId);
    request.set_instance_id(ctx.instanceId);
    request.set_generation(ctx.generation);
    request.set_lease_token(ctx.leaseToken);
    dcp::worker::v1::UnregisterModelResponse response;
    brpc::Controller controller;
    controller.set_timeout_ms(dcp::kPluginRegistrationRpcTimeoutMs);
    stub.UnregisterModel(&controller, &request, &response, nullptr);
    return !controller.Failed() && response.code() == 0;
}

/**
 * @brief 后台持续重试注册（指数退避 1s→60s）
 */
void BackgroundRegisterToWorker(RegistrationContext ctx, const std::atomic<bool>& stopFlag)
{
    int backoffMs = 1000;
    constexpr int kMaxBackoffMs = 60000;

    INFOLOG("Starting background registration retry for plugin_id=%s", ctx.pluginId.c_str());

    while (!stopFlag.load(std::memory_order_relaxed)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(backoffMs));

        if (stopFlag.load(std::memory_order_relaxed)) {
            break;
        }

        if (DoRegisterToWorker(ctx)) {
            INFOLOG("Registration succeeded: plugin_id=%s port=%d", ctx.pluginId.c_str(), ctx.regReq.port());
            return;
        }

        backoffMs = std::min(backoffMs * 2, kMaxBackoffMs);
    }
}

}  // namespace

int main(int argc, char* argv[]) {
    if (argc < 5) {
        ERRLOG("Usage: %s <listen_endpoint> <startup_notify_fd> <plugin_dir> <library>",
               argc > 0 ? argv[0] : "dcp_plugin_host");
        return 1;
    }

    std::string listenEndpoint = argv[1];
    int startupNotifyFd = std::stoi(argv[2]);
    std::string manifestPath = argv[3];
    std::string library = argv[4];

    // 初始化日志：读 dcp.yaml 的 logging 段，写 ./logs/plugin_host.log
    dcp::AppConfig appConfig;
    static const char* kCfgPaths[] = {"./Config/dcp.yaml", "/opt/dcp/conf/dcp.yaml"};
    for (const auto* cfgPath : kCfgPaths) {
        if (fs::exists(cfgPath)) {
            appConfig.LoadFromFile(cfgPath);
            break;
        }
    }
    dcp::log::Init(appConfig.logging, "./logs/plugin_host.log");

    if (library.empty()) {
        ERRLOG("library is required");
        return 1;
    }
    if (manifestPath.empty()) {
        ERRLOG("plugin_dir is required");
        return 1;
    }

    // 1. 加载 manifest（模式 A 完整 / 模式 B 最小）
    dcp::PluginManifest manifest;
    std::string error;
    if (!LoadManifestFromPath(manifestPath, library, &manifest, &error)) {
        ERRLOG("Failed to load manifest from %s: %s", manifestPath.c_str(), error.c_str());
        return 1;
    }

    // 2. dlopen IPlugin .so 并构造/初始化
    dcp::DestroyPluginFunc destroyFn = nullptr;
    dcp::IPlugin* pluginPtr = LoadAndInitPlugin(library, manifest, &destroyFn);
    if (!pluginPtr) {
        return 1;
    }
    std::unique_ptr<dcp::IPlugin, dcp::DestroyPluginFunc> plugin(pluginPtr, destroyFn);

    // 3. 取运行时 manifest
    const dcp::PluginManifest& runtimeManifest = plugin->GetManifest();

    // 4. 创建服务、启动 brpc Server、通知父进程
    dcp::PluginHostService service(std::move(plugin), runtimeManifest);

    brpc::Server server;
    if (server.AddService(&service, brpc::SERVER_DOESNT_OWN_SERVICE) != 0) {
        ERRLOG("Failed to add service");
        return 1;
    }

    brpc::ServerOptions options;
    options.idle_timeout_sec = -1;

    if (server.Start(listenEndpoint.c_str(), &options) != 0) {
        ERRLOG("Failed to start server on %s", listenEndpoint.c_str());
        return 1;
    }
    std::string actualEndpoint = butil::endpoint2str(server.listen_address()).c_str();

    if (startupNotifyFd >= 0) {
        const auto addr = server.listen_address();
        const std::string endpoint = "127.0.0.1:" + std::to_string(addr.port);
        const std::string message = endpoint + "\n";
        if (write(startupNotifyFd, message.data(), message.size()) < 0) {
            ERRLOG("Failed to report endpoint via fd %d", startupNotifyFd);
            return 1;
        }
        close(startupNotifyFd);
    }

    int actualPort = server.listen_address().port;
    INFOLOG("Plugin %s v%s listening on %s", runtimeManifest.pluginId.c_str(), runtimeManifest.pluginVersion.c_str(),
            actualEndpoint.c_str());

    // brpc 的 RunUntilAskedToQuit 默认仅处理 SIGINT；为 SIGTERM 接入同一优雅退出路径
    std::signal(SIGTERM, [](int) { brpc::AskToQuit(); });

    // 5. 自注册到 Worker
    auto regCtx = PrepareRegistrationContext(runtimeManifest, actualPort);
    if (regCtx) {
        if (!TryAutoRegisterToWorker(*regCtx)) {
            std::atomic<bool> stopFlag{false};
            std::thread bgThread(BackgroundRegisterToWorker, std::move(*regCtx), std::ref(stopFlag));
            bgThread.detach();
            server.RunUntilAskedToQuit();
            stopFlag.store(true, std::memory_order_relaxed);
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        } else {
            server.RunUntilAskedToQuit();
            if (!DoUnregisterFromWorker(*regCtx)) {
                WARNLOG("插件条件注销失败: plugin_id=%s instance_id=%s", regCtx->pluginId.c_str(),
                        regCtx->instanceId.c_str());
            }
        }
    } else {
        INFOLOG("No dcp.yaml found or incomplete config, skipping auto-registration");
        server.RunUntilAskedToQuit();
    }

    dcp::log::Shutdown();
    return 0;
}
