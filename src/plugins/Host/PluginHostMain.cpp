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
 *   argv[3] = plugin_dir        插件包根目录（含 plugin.yaml 或 model_info.json）
 *   argv[4] = library           IPlugin 工厂 .so 路径
 *   --plugin_db                 插件权威数据库路径
 *
 * 仅处理 IPlugin 模型插件（plugin.yaml + IPlugin .so）。
 * ZIP 算法包由 dcp_model_host 专属处理。
 *
 * 流程：
 * 1. 解析位置参数，加载 plugin.yaml → PluginManifest
 * 2. dlopen IPlugin .so，通过 DCPCreatePlugin 构造实例
 * 3. 取 runtimeManifest = GetManifest()，并从 plugin.db 解析 Host 正数身份
 * 4. 生成 host/<plugin_id> 正式路由
 * 5. 创建 PluginHostService 注册到 brpc Server
 * 6. 动态端口绑定 → 通知父进程
 * 7. 自注册到 Worker，并持续续租；Worker 重启后自动重注册
 * 8. 阻塞服务
 */

#include <dlfcn.h>
#include <unistd.h>
#include <algorithm>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <brpc/server.h>
#include <openssl/sha.h>

#include "Identity/Uuid.h"
#include "Config/YamlReader.h"
#include "Log/Log.h"
#include "PluginHostConfig.h"
#include "PluginHostService.h"
#include "PluginManifestLoader.h"
#include "Registry/HostRegistry.h"
#include "RegistrationSession.h"
#include "plugins/IPlugin.h"
#include "plugin_registration.pb.h"

namespace fs = std::filesystem;

namespace {

/**
 * @brief 从 plugin.yaml 加载 PluginManifest
 */
bool LoadManifestFromPath(const std::string& manifestPath, const std::string& /*library*/,
                          dcp::PluginManifest* manifest, std::string* pluginName, std::string* error)
{
    return dcp::LoadPluginManifest(manifestPath, manifest, pluginName, error);
}

/**
 * @brief dlopen 插件 .so 并调用 DCPCreatePlugin 构造 IPlugin 实例
 */
dcp::IPlugin* LoadAndInitPlugin(const std::string& library, const dcp::PluginManifest& manifest,
                                dcp::DestroyPluginFunc* outDestroyFn)
{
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

    dcp::IPlugin* pluginPtr = nullptr;
    try {
        pluginPtr = createFn(&manifest);
    } catch (const std::exception& error) {
        ERRLOG("DCPCreatePlugin 抛出异常: %s", error.what());
        dlclose(handle);
        return nullptr;
    } catch (...) {
        ERRLOG("DCPCreatePlugin 抛出未知异常");
        dlclose(handle);
        return nullptr;
    }
    if (!pluginPtr) {
        ERRLOG("DCPCreatePlugin returned nullptr");
        dlclose(handle);
        return nullptr;
    }

    int initRc = -1;
    try {
        initRc = pluginPtr->Initialize();
    } catch (const std::exception& error) {
        ERRLOG("插件 Initialize 抛出异常: %s", error.what());
    } catch (...) {
        ERRLOG("插件 Initialize 抛出未知异常");
    }
    if (initRc != 0) {
        ERRLOG("plugin Initialize failed: rc=%d", initRc);
        try {
            destroyFn(pluginPtr);
        } catch (...) {
            ERRLOG("DCPDestroyPlugin 抛出异常");
        }
        dlclose(handle);
        return nullptr;
    }

    *outDestroyFn = destroyFn;
    return pluginPtr;
}

// ===== 自注册数据结构（在 main() 返回前保持有效） =====

struct RegistrationContext
{
    std::string routeKey;
    std::string instanceId;
    dcp::worker::v1::RegisterPluginRequest regReq;
    std::string workerEndpoint;
};

/**
 * @brief 计算宿主插件元数据摘要
 *
 * 对调用契约相关字段（pluginVersion / protocolVersion / routeKey / 排序后的 algorithms）
 * 的规范化串做 SHA256 前 16 字节 hex。routeKey 由权威 plugin_id 生成，
 * metadata_digest 区分同一正式路由的不同契约版本。
 */
std::string ComputeHostMetadataDigest(const dcp::PluginManifest& manifest, const std::string& routeKey)
{
    std::vector<std::string> algorithms = manifest.algorithms;
    std::sort(algorithms.begin(), algorithms.end());
    std::string canonical;
    canonical.append(manifest.pluginVersion);
    canonical.push_back('|');
    canonical.append(std::to_string(manifest.protocolVersion));
    canonical.push_back('|');
    canonical.append(routeKey);
    canonical.push_back('|');
    for (const auto& algorithm : algorithms) {
        canonical.append(algorithm);
        canonical.push_back(';');
    }
    unsigned char hash[SHA256_DIGEST_LENGTH];
    SHA256(reinterpret_cast<const unsigned char*>(canonical.data()), canonical.size(), hash);
    char buf[3];
    std::string hex;
    hex.reserve(32);
    for (int i = 0; i < 16; ++i) {
        std::snprintf(buf, sizeof(buf), "%02x", hash[i]);
        hex.append(buf, 2);
    }
    return hex;
}

/**
 * @brief 准备自注册上下文：字段全部取自 runtimeManifest
 */
std::unique_ptr<RegistrationContext> PrepareRegistrationContext(const dcp::PluginManifest& runtimeManifest,
                                                                std::int64_t pluginId, const std::string& routeKey,
                                                                const std::string& instanceId,
                                                                const std::string& advertisedEndpoint,
                                                                const std::string& workerEndpoint)
{
    auto context = std::make_unique<RegistrationContext>();
    context->routeKey = routeKey;
    context->instanceId = instanceId;
    context->workerEndpoint = workerEndpoint;

    context->regReq.set_route_key(routeKey);
    context->regReq.set_instance_id(context->instanceId);
    context->regReq.set_rpc_endpoint(advertisedEndpoint);
    context->regReq.set_protocol_version(static_cast<std::uint32_t>(runtimeManifest.protocolVersion));
    context->regReq.set_plugin_version(runtimeManifest.pluginVersion);
    context->regReq.set_metadata_digest(ComputeHostMetadataDigest(runtimeManifest, routeKey));
    auto* compatibilityMetadata = context->regReq.mutable_compatibility_metadata();
    compatibilityMetadata->set_plugin_id(pluginId);
    compatibilityMetadata->set_plugin_type("host");
    for (const auto& algorithm : runtimeManifest.algorithms) {
        compatibilityMetadata->add_algorithms(algorithm);
    }

    return context;
}

}  // namespace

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
    std::string manifestPath = argv[3];
    std::string library = argv[4];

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

    if (library.empty()) {
        ERRLOG("必须提供插件动态库路径");
        return 1;
    }
    if (manifestPath.empty()) {
        ERRLOG("必须提供插件目录");
        return 1;
    }

    // 1. 加载 manifest（模式 A 完整 / 模式 B 最小）
    dcp::PluginManifest manifest;
    std::string pluginName;
    std::string error;
    if (!LoadManifestFromPath(manifestPath, library, &manifest, &pluginName, &error)) {
        ERRLOG("Failed to load manifest from %s: %s", manifestPath.c_str(), error.c_str());
        return 1;
    }

    const dcp::HostResolutionResult identity =
        dcp::HostRegistry(pluginDatabasePath).Resolve(pluginName, manifest.pluginVersion);
    if (!identity.IsResolved()) {
        ERRLOG("Host plugin_id 解析失败: name=%s version=%s error=%s", pluginName.c_str(),
               manifest.pluginVersion.c_str(), identity.message.c_str());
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
    if (runtimeManifest.pluginVersion != manifest.pluginVersion ||
        runtimeManifest.protocolVersion != manifest.protocolVersion) {
        ERRLOG("Host 运行时清单与包清单不一致: name=%s", pluginName.c_str());
        return 1;
    }
    const dcp::HostIdentity& hostIdentity = *identity.identity;
    const std::int64_t pluginId = hostIdentity.pluginId;
    const std::string& routeKey = hostIdentity.routeKey;

    const std::string instanceId = dcp::GenerateUuidV4();
    // metadata_digest 与注册请求保持同一来源（ComputeHostMetadataDigest），否则 Worker
    // Handshake 校验（handshakeResponse.metadata_digest == request.metadata_digest）会失败。
    const std::string metadataDigest = ComputeHostMetadataDigest(runtimeManifest, routeKey);

    // 4. 创建服务、启动 brpc Server、通知父进程
    dcp::PluginHostService service(std::move(plugin), runtimeManifest, routeKey, instanceId, metadataDigest);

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
    INFOLOG("Plugin %s v%s listening on %s", routeKey.c_str(), runtimeManifest.pluginVersion.c_str(),
            actualEndpoint.c_str());

    // brpc 的 RunUntilAskedToQuit 默认仅处理 SIGINT；为 SIGTERM 接入同一优雅退出路径
    std::signal(SIGTERM, [](int) { brpc::AskToQuit(); });

    // 5. 自注册到 Worker
    std::string advertisedEndpoint = actualEndpoint;
    if (advertisedEndpoint.rfind("0.0.0.0:", 0) == 0) {
        advertisedEndpoint = "127.0.0.1:" + std::to_string(actualPort);
    }
    auto regCtx = processConfig.workerEndpoint.has_value()
                      ? PrepareRegistrationContext(runtimeManifest, pluginId, routeKey, instanceId, advertisedEndpoint,
                                                   *processConfig.workerEndpoint)
                      : nullptr;
    if (regCtx) {
        dcp::RegistrationSessionOptions sessionOptions;
        sessionOptions.registrationRequest.CopyFrom(regCtx->regReq);
        sessionOptions.workerEndpoint = regCtx->workerEndpoint;
        dcp::RegistrationSession registrationSession(std::move(sessionOptions));
        if (!registrationSession.Start()) {
            WARNLOG("初始注册失败，将在后台持续重试: route_key=%s", regCtx->routeKey.c_str());
        }
        server.RunUntilAskedToQuit();
        registrationSession.Stop();
    } else {
        INFOLOG("未配置 Plugin Worker 注册端点，跳过自动注册");
        server.RunUntilAskedToQuit();
    }

    dcp::log::Shutdown();
    return 0;
}
