/**
 * @file PluginHostAppBase.cpp
 * @brief ModelHost / PluginHost 宿主进程公共生命周期骨架实现
 */

#include "PluginHostAppBase.h"

#include <chrono>
#include <stdexcept>
#include <utility>

#include <brpc/protocol.h>
#include <brpc/server.h>

#include "Identity/Uuid.h"
#include "Log/Log.h"
#include "PluginRuntime.h"
#include "PluginRuntimeV2Adapter.h"
#include "RegistrationSession.h"
#include "plugins/Identity/PluginIdentityResolver.h"

namespace dcp::plugin {

PluginHostAppBase::PluginHostAppBase(PluginProcessConfig processConfig) : m_processConfig(std::move(processConfig)) {}

PluginHostAppBase::~PluginHostAppBase()
{
    // 兜底停止；正常路径子类析构已先行 Stop（幂等），此处直接返回
    Stop();
}

bool PluginHostAppBase::BuildRuntimeLocked(StartupInfo* info)
{
    const auto& config = m_processConfig;
    ValidatePluginProcessConfig(config);
    if (config.packageDir.empty() || config.pluginDbPath.empty() || config.listenEndpoint.empty()) {
        throw std::runtime_error(std::string(HostDisplayName()) +
                                 " 服务模式必须配置 package_dir、plugin.db 与 listen_endpoint");
    }

    info->instanceId = GenerateUuidV4();
    m_components.resolver = std::make_unique<PluginIdentityResolver>(config.pluginDbPath);

    LoadedExecutor loaded;
    if (!LoadExecutorLocked(config, &loaded) || !loaded.executor) {
        return false;
    }

    const PluginInfo identity = loaded.executor->Identity();
    if (!IsValidPluginKey(identity.key)) {
        ERRLOG("PluginKey 解析失败: dir=%s plugin_db=%s", config.packageDir.c_str(), config.pluginDbPath.c_str());
        return false;
    }

    info->plugin = identity;
    info->routeKey = MakeRouteKey(identity.key);
    info->version = loaded.version;

    PluginRuntimeOptions runtimeOptions;
    runtimeOptions.instanceId = info->instanceId;
    runtimeOptions.shutdownTimeout = config.shutdownTimeout;
    runtimeOptions.shutdown = m_shutdown;
    // “0 = 继承插件包声明”只在本装配点解析；解析后的值进入归一化层，
    // PluginExecutionState 会拒绝 maxRunning == 0。两类宿主的清单解析已各自拒绝
    // 非正 max_concurrency（HostExecutor 显式校验、ModelExecutor 经 readPositiveSize），
    // 因此此处无需重复检查；maxQueued == 0 在归一化层表示“不允许排队”，属合法值
    runtimeOptions.maxRunning = config.maxRunning == 0 ? loaded.maxRunning : config.maxRunning;
    runtimeOptions.maxQueued = config.maxQueued == 0 ? loaded.maxQueued : config.maxQueued;
    runtimeOptions.maxPayloadBytes = loaded.maxPayloadBytes;
    // 宿主已归一化结果上限：Model 单独设置 256 MiB，Host 保留原有 64 MiB 运行时封顶
    if (loaded.maxResultBytes > 0) {
        runtimeOptions.maxResultBytes = loaded.maxResultBytes;
    }
    // 执行超时传通：包声明优先，未声明时沿用运行时默认看门狗
    if (loaded.executionTimeoutMs > 0) {
        runtimeOptions.executionTimeout = std::chrono::milliseconds(loaded.executionTimeoutMs);
    }
    m_components.runtime = std::make_unique<PluginRuntime>(std::move(loaded.executor), std::move(runtimeOptions));
    m_components.runtimeV2 = std::make_unique<PluginRuntimeV2Adapter>(*m_components.runtime);
    return true;
}

bool PluginHostAppBase::StartServerLocked()
{
    m_components.server = std::make_shared<brpc::Server>();
    if (m_components.server->AddService(m_components.runtimeV2.get(), brpc::SERVER_DOESNT_OWN_SERVICE) != 0) {
        ERRLOG("向 brpc Server 添加 %s v2 服务失败", HostDisplayName());
        return false;
    }

    brpc::ServerOptions serverOptions;
    serverOptions.idle_timeout_sec = -1;
    serverOptions.num_threads = static_cast<int>(m_processConfig.workerThreads);
    if (m_components.server->Start(m_processConfig.listenEndpoint.c_str(), &serverOptions) != 0) {
        ERRLOG("启动 %s 服务监听失败: endpoint=%s", HostDisplayName(), m_processConfig.listenEndpoint.c_str());
        return false;
    }
    m_serverStarted = true;
    return true;
}

void PluginHostAppBase::StartRegistrationLocked(const StartupInfo& info)
{
    if (m_processConfig.workerEndpoint.empty()) {
        return;
    }

    RegistrationSessionOptions sessionOptions;
    sessionOptions.workerEndpoint = m_processConfig.workerEndpoint;
    sessionOptions.plugin = info.plugin;
    sessionOptions.instanceId = info.instanceId;
    sessionOptions.pluginEndpoint = m_processConfig.advertiseEndpoint;
    sessionOptions.heartbeatInterval = m_processConfig.heartbeatInterval;
    m_components.registrationSession = std::make_unique<RegistrationSession>(std::move(sessionOptions));
    if (!m_components.registrationSession->Start()) {
        WARNLOG("初始注册失败，将在后台持续重试: route_key=%s", info.routeKey.c_str());
    }
}

bool PluginHostAppBase::ResetLocked()
{
    if (m_serverStarted && m_components.server) {
        m_components.server->Stop(0);
    }
    if (m_components.runtime) {
        m_components.runtime->RequestStop();
    }
    if (m_components.registrationSession) {
        m_components.registrationSession->Stop();
        m_components.registrationSession.reset();
    }
    if (m_serverStarted && m_components.server) {
        m_components.server->Join();
    }
    m_serverStarted = false;
    m_components.server.reset();
    m_components.runtimeV2.reset();
    if (m_components.runtime) {
        m_cleanupSucceeded = m_components.runtime->WaitStopped();
        m_components.runtime.reset();
    }
    m_components.resolver.reset();
    OnResetExtrasLocked();
    return m_cleanupSucceeded;
}

bool PluginHostAppBase::Start()
{
    // 大结果（≤256MB）需跨 brpc 传输：抬高全局 max_body_size（默认 64MB）；
    // protobuf 单消息流上限由 brpc 依据该值自动放开，无需单独设置
    constexpr auto kBrpcMaxBodySize = 512ull * 1024 * 1024;
    if (brpc::FLAGS_max_body_size < kBrpcMaxBodySize) {
        brpc::FLAGS_max_body_size = kBrpcMaxBodySize;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_state == State::kRunning) {
        return true;
    }
    if (!m_cleanupSucceeded) {
        return false;
    }
    if (m_shutdown->Deadline() != std::chrono::steady_clock::time_point::max()) {
        m_shutdown = std::make_shared<PluginShutdown>();
    }
    m_state = State::kStarting;

    const auto rollback = [this]() {
        ResetLocked();
        m_state = State::kStopped;
        return false;
    };

    try {
        StartupInfo info;
        if (!BuildRuntimeLocked(&info) || !StartServerLocked() || !OnServerStartedLocked()) {
            return rollback();
        }
        INFOLOG("%s %s v%s listening on %s", HostDisplayName(), info.routeKey.c_str(), info.version.c_str(),
                m_processConfig.listenEndpoint.c_str());
        StartRegistrationLocked(info);
        m_state = State::kRunning;
        return true;
    } catch (const std::exception& error) {
        ERRLOG("%s 启动异常: %s", HostDisplayName(), error.what());
    } catch (...) {
        ERRLOG("%s 启动发生未知异常", HostDisplayName());
    }
    return rollback();
}

bool PluginHostAppBase::RunUntilAskedToQuit()
{
    std::shared_ptr<PluginShutdown> shutdown;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_state != State::kRunning) {
            return false;
        }
        shutdown = m_shutdown;
    }
    while (!brpc::IsAskedToQuit() && !shutdown->WaitForRequest(std::chrono::milliseconds(50))) {
    }
    return !shutdown->Faulted();
}

bool PluginHostAppBase::Stop()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_state == State::kStopped) {
        return m_cleanupSucceeded;
    }
    m_shutdown->Request(m_processConfig.shutdownTimeout);
    m_state = State::kStopping;
    const bool result = ResetLocked();
    m_state = State::kStopped;
    return result;
}

}  // namespace dcp::plugin
