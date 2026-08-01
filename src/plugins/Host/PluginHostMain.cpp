/**
 * @file PluginHostMain.cpp
 * @brief 框架插件宿主进程入口（dcp_plugin_host）
 *
 * 用法：dcp_plugin_host <listen_endpoint> <startup_notify_fd> <plugin_dir> <library>
 *       --plugin_db=<path> [--config=<path>]
 *
 * 位置参数（由启动脚本或 Docker entrypoint 传入）：
 *   argv[1] = listen_endpoint   监听地址（如 0.0.0.0:8721）
 *   argv[2] = startup_notify_fd 启动通知管道写端 fd（-1 表示不需要通知）
 *   argv[3] = plugin_dir        插件包根目录（含 plugin.yaml）
 *   argv[4] = library           IPlugin 工厂 .so 路径（保留参数兼容性）
 *   --plugin_db                 插件权威数据库路径
 *
 * 流程：
 * 1. 解析位置参数
 * 2. HostExecutor::Load 完成 plugin.yaml 解析、身份解析、dlopen、IPlugin 初始化
 * 3. 创建 PluginRuntime 注册到 brpc Server
 * 4. 动态端口绑定 → 通知父进程
 * 5. 自注册到 Worker，并持续续租
 * 6. 阻塞服务
 */

#include <unistd.h>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <brpc/server.h>

#include "Identity/Uuid.h"
#include "Config/YamlReader.h"
#include "Log/Log.h"
#include "PluginHostConfig.h"
#include "plugins/Core/PluginRuntime.h"
#include "plugins/Core/RegistrationSession.h"
#include "plugins/Host/Executor/HostExecutor.h"
#include "plugins/Identity/PluginIdentityResolver.h"
#include "plugin_registration.pb.h"

namespace fs = std::filesystem;

int main(int argc, char* argv[])
{
    if (argc < 5) {
        ERRLOG(
            "用法: %s <listen_endpoint> <startup_notify_fd> <plugin_dir> <library> "
            "--plugin_db=<path> [--config=<path>]",
            argc > 0 ? argv[0] : "dcp_plugin_host");
        return 1;
    }

    std::string listenEndpoint = argv[1];
    int startupNotifyFd = std::stoi(argv[2]);
    std::string pluginDir = argv[3];

    std::string pluginDatabasePath;
    for (int argumentIndex = 5; argumentIndex < argc; ++argumentIndex) {
        const std::string argument = argv[argumentIndex];
        constexpr std::string_view kPluginDatabasePrefix = "--plugin_db=";
        if (argument.rfind(kPluginDatabasePrefix, 0) == 0) {
            pluginDatabasePath = argument.substr(kPluginDatabasePrefix.size());
        }
    }
    if (pluginDatabasePath.empty()) {
        ERRLOG("必须通过 --plugin_db=<path> 提供插件权威数据库");
        return 1;
    }

    std::string configPath = dcp::ParseConfigPath(argc, argv, "config/dcp.yaml");
    if (!fs::exists(configPath) && configPath == "config/dcp.yaml" && fs::exists("/opt/dcp/conf/dcp.yaml")) {
        configPath = "/opt/dcp/conf/dcp.yaml";
    }
    dcp::PluginHostProcessConfig processConfig;
    if (fs::exists(configPath)) {
        try {
            processConfig = dcp::LoadPluginHostProcessConfig(configPath);
        } catch (const std::exception& error) {
            ERRLOG("PluginHost 配置加载失败: %s", error.what());
            return 1;
        }
    }
    dcp::log::Init(processConfig.logging, "./logs/plugin_host.log");

    if (pluginDir.empty()) {
        ERRLOG("必须提供插件目录");
        return 1;
    }

    // 加载 Host 插件执行器（plugin.yaml 解析 + 身份解析 + dlopen + IPlugin 初始化）
    dcp::plugin::PluginIdentityResolver resolver(pluginDatabasePath);
    std::string loadError;
    auto executor = dcp::plugin::HostExecutor::Load(pluginDir, &resolver, loadError);
    if (!executor) {
        ERRLOG("Host 插件加载失败: dir=%s error=%s", pluginDir.c_str(), loadError.c_str());
        return 1;
    }

    // 在 move 前保存注册所需信息
    const std::int64_t pluginId = executor->Descriptor().identity.pluginId;
    const std::string routeKey = "host/" + std::to_string(pluginId);
    const std::string instanceId = dcp::GenerateUuidV4();
    const std::string pluginVersion = executor->PluginVersion();
    const std::string contractDigest = executor->Descriptor().contractDigest;
    const int protocolVersion = executor->ProtocolVersion();
    const std::vector<std::string> capabilities = executor->Descriptor().capabilities;

    // 创建 PluginRuntime 并启动 brpc Server
    dcp::plugin::PluginRuntimeOptions runtimeOptions;
    runtimeOptions.routeKey = routeKey;
    runtimeOptions.instanceId = instanceId;
    runtimeOptions.pluginVersion = pluginVersion;
    runtimeOptions.maxRunning = static_cast<std::size_t>(executor->MaxConcurrency());
    runtimeOptions.maxQueued = static_cast<std::size_t>(executor->MaxQueueDepth());
    runtimeOptions.maxPayloadBytes = executor->MaxPayloadBytes();
    dcp::plugin::PluginRuntime runtime(std::move(executor), std::move(runtimeOptions));

    brpc::Server server;
    if (server.AddService(&runtime, brpc::SERVER_DOESNT_OWN_SERVICE) != 0) {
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
    INFOLOG("Plugin %s v%s listening on %s", routeKey.c_str(), pluginVersion.c_str(), actualEndpoint.c_str());

    std::signal(SIGTERM, [](int) { brpc::AskToQuit(); });

    // 自注册到 Worker
    std::string advertisedEndpoint = actualEndpoint;
    if (advertisedEndpoint.rfind("0.0.0.0:", 0) == 0) {
        advertisedEndpoint = "127.0.0.1:" + std::to_string(actualPort);
    }

    if (processConfig.workerEndpoint.has_value()) {
        dcp::worker::v1::RegisterPluginRequest registrationRequest;
        registrationRequest.set_route_key(routeKey);
        registrationRequest.set_instance_id(instanceId);
        registrationRequest.set_rpc_endpoint(advertisedEndpoint);
        registrationRequest.set_protocol_version(static_cast<std::uint32_t>(protocolVersion));
        registrationRequest.set_plugin_version(pluginVersion);
        registrationRequest.set_metadata_digest(contractDigest);
        auto* pluginDescriptorProto = registrationRequest.mutable_plugin_descriptor();
        pluginDescriptorProto->set_plugin_id(pluginId);
        pluginDescriptorProto->set_type(dcp::v1::PLUGIN_TYPE_HOST);
        for (const auto& algorithm : capabilities) {
            pluginDescriptorProto->mutable_host()->add_capabilities(algorithm);
        }

        dcp::RegistrationSessionOptions sessionOptions;
        sessionOptions.registrationRequest.CopyFrom(registrationRequest);
        sessionOptions.workerEndpoint = *processConfig.workerEndpoint;
        dcp::RegistrationSession registrationSession(std::move(sessionOptions));
        if (!registrationSession.Start()) {
            WARNLOG("初始注册失败，将在后台持续重试: route_key=%s", routeKey.c_str());
        }
        server.RunUntilAskedToQuit();
        registrationSession.Stop();
    } else {
        INFOLOG("未配置 Plugin Worker 注册端点，跳过自动注册");
        server.RunUntilAskedToQuit();
    }

    runtime.Stop();
    dcp::log::Shutdown();
    return 0;
}
