/**
 * @file WorkerApp.cpp
 * @brief Worker 进程应用层封装实现文件
 *
 * @section worker_app_impl_flow 启动流程
 *
 * 1. 构造 WorkerApp：创建 TaskService、MasterSession
 * 2. Start()：启动 RPC Server、经 MasterSession 注册并启动后台上报
 * 3. RunUntilAskedToQuit()：阻塞运行直到退出信号
 * 4. Stop()：停止入口与状态生产者 → MasterSession 固定顺序停机（含注销）
 *
 * @see dcp::WorkerApp
 */

#include "WorkerApp.h"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <stdexcept>
#include <utility>

#include <brpc/server.h>
#include <bthread/bthread.h>

#include "Config/YamlReader.h"
#include "Log/Log.h"

namespace dcp {

namespace {

TaskServiceOptions MakeTaskServiceOptions(const WorkerApp::Options& options)
{
    TaskServiceOptions serviceOptions = options.taskService;
    serviceOptions.maxTasks = static_cast<std::size_t>(options.maxConcurrency > 0 ? options.maxConcurrency : 4);
    return serviceOptions;
}

PluginClientOptions MakePluginClientOptions(const WorkerApp::Options& options)
{
    PluginClientOptions clientOptions;
    clientOptions.connectTimeoutMs = options.pluginChannel.connectTimeoutMs;
    clientOptions.rpcTimeoutMs = options.pluginChannel.rpcTimeoutMs;
    clientOptions.maxRetry = options.pluginChannel.maxRetry;
    clientOptions.handshakeTimeout = options.pluginHandshake.timeout;
    clientOptions.healthTimeout = std::chrono::milliseconds(std::max(1, options.healthProbeRpcTimeoutMs));
    return clientOptions;
}

PluginServiceOptions MakePluginServiceOptions(const WorkerApp::Options& options)
{
    PluginServiceOptions serviceOptions;
    serviceOptions.probeInterval = std::chrono::milliseconds(options.healthProbeIntervalMs);
    serviceOptions.failureThreshold = 2;
    serviceOptions.leaseTtlMs = options.pluginLeaseTtlMs;
    return serviceOptions;
}

MasterSessionOptions MakeMasterSessionOptions(const WorkerApp::Options& options)
{
    MasterSessionOptions sessionOptions = options.masterSession;
    sessionOptions.masterAddress = options.masterControlAddress;
    sessionOptions.workerEndpoint = options.workerEndpoint;
    sessionOptions.maxConcurrency = options.maxConcurrency;
    return sessionOptions;
}

}  // namespace

/**
 * @brief 构造函数（使用 Options）
 */
WorkerApp::WorkerApp(const Options& options)
    : m_masterControlAddress(options.masterControlAddress),
      m_workerEndpoint(options.workerEndpoint),
      m_maxConcurrency(options.maxConcurrency),
      m_pluginRuntimeDatabasePath(options.pluginRuntimeDatabasePath),
      m_allowedPluginEndpointHosts(options.allowedPluginEndpointHosts),
      m_masterSessionOptions(MakeMasterSessionOptions(options)),
      m_failStartStage(options.failStartStage),
      m_pluginDirectory(PluginDirectoryOptions{std::chrono::milliseconds(options.pluginLeaseTtlMs), {}}),
      m_pluginClient(MakePluginClientOptions(options)),
      m_pluginService(MakePluginServiceOptions(options), m_pluginDirectory, m_pluginClient),
      m_registrationRpc(std::make_unique<PluginRegistrationRpc>(m_pluginService, options.pluginLeaseTtlMs)),
      m_taskService(std::make_unique<TaskService>(MakeTaskServiceOptions(options), m_pluginService)),
      m_masterSession(std::make_unique<MasterSession>(m_masterSessionOptions)),
      m_rpcServer()
{
}

WorkerApp::~WorkerApp()
{
    // 兜底：确保异常退出路径（栈展开 / 忘记显式调 Stop()）也能向 Master 注销
    // Stop() 内部通过生命周期状态机保证幂等
    Stop();
}

bool WorkerApp::Start()
{
    {
        std::unique_lock<bthread::Mutex> lock(m_lifecycleMutex);
        while (m_state == State::kStarting) {
            m_lifecycleCondition.wait(lock);
        }
        if (m_state == State::kRunning) {
            return true;
        }
        if (m_state != State::kCreated) {
            return false;
        }
        m_state = State::kStarting;
        m_stopRequested = false;
    }

    StartProgress progress;
    const bool started = StartImpl(&progress);
    bool shouldRollback = !started;
    {
        std::lock_guard<bthread::Mutex> lock(m_lifecycleMutex);
        shouldRollback = shouldRollback || m_stopRequested;
        if (!shouldRollback) {
            m_state = State::kRunning;
            m_lifecycleCondition.notify_all();
            return true;
        }
    }
    RollbackStart(progress);
    {
        std::lock_guard<bthread::Mutex> lock(m_lifecycleMutex);
        m_state = m_stopRequested ? State::kStopped : State::kFailed;
        m_lifecycleCondition.notify_all();
    }
    return false;
}

bool WorkerApp::StartImpl(StartProgress* progress)
{
    m_registrationRpc->SetAllowedEndpointHosts(m_allowedPluginEndpointHosts);

    const int maxConcurrency = m_maxConcurrency > 0 ? m_maxConcurrency : 4;

    // 步骤 1：启动 RPC Server，同时暴露任务服务和插件注册服务。
    m_rpcServer.reset(new brpc::Server());
    m_taskRpc.reset(new TaskRpc(m_taskService.get(), m_masterSession->InstanceId()));

    if (m_rpcServer->AddService(m_taskRpc.get(), brpc::SERVER_DOESNT_OWN_SERVICE) != 0) {
        ERRLOG("TaskRpc 注册到 RPC Server 失败");
        return false;
    }

    if (m_rpcServer->AddService(m_registrationRpc.get(), brpc::SERVER_DOESNT_OWN_SERVICE) != 0) {
        ERRLOG("PluginRegistryService 注册到 RPC Server 失败");
        return false;
    }

    brpc::ServerOptions serverOpts;
    serverOpts.max_concurrency = maxConcurrency;
    // 绑定到 m_workerEndpoint（端口 0 时由内核原子分配），读回真实监听地址。
    // 固定/动态端口统一此路径，无预分配端口、无 TOCTOU 竞争。
    if (m_rpcServer->Start(m_workerEndpoint.c_str(), &serverOpts) != 0) {
        ERRLOG("Worker RPC Server 启动失败：%s", m_workerEndpoint.c_str());
        return false;
    }
    progress->serverStarted = true;

    butil::EndPoint endpoint = m_rpcServer->listen_address();
    m_workerEndpoint = butil::endpoint2str(endpoint).c_str();
    INFOLOG("RPC server started on: %s", m_workerEndpoint.c_str());
    if (IsStopRequested()) {
        return false;
    }

    // 步骤 2：建立 Master 会话（注册 + 快照/事件后台上报）。
    // 插件在 Worker 启动后自注册；能力变化通过快照上报，Master 按 route_key 调度。
    m_masterSession->SetWorkerEndpoint(m_workerEndpoint);
    if (ShouldFailStartStage(StartStage::kMasterSession) || !m_masterSession->Start(m_pluginService, *m_taskService)) {
        ERRLOG("MasterSession 启动失败：master=%s", m_masterControlAddress.c_str());
        return false;
    }
    progress->masterSessionStarted = true;
    if (IsStopRequested()) {
        return false;
    }

    // 步骤 3：启动健康探测（层 3）：清理崩溃且永不重注册的插件残留路由
    if (ShouldFailStartStage(StartStage::kHealthProbe) || !m_pluginService.Start()) {
        return false;
    }
    progress->healthProbeStarted = true;
    if (ShouldFailStartStage(StartStage::kTaskMonitor) || !m_taskService->Start()) {
        return false;
    }
    progress->taskMonitorStarted = true;

    // 全部子模块就绪并注册后，才放行 Task RPC
    m_taskRpc->SetReady(true);
    return true;
}

void WorkerApp::RunUntilAskedToQuit()
{
    std::unique_lock<bthread::Mutex> lock(m_lifecycleMutex);
    while (m_state == State::kStarting) {
        m_lifecycleCondition.wait(lock);
    }
    while (m_state == State::kRunning && !brpc::IsAskedToQuit()) {
        m_lifecycleCondition.wait_for(lock, 100 * 1000LL);
    }
    const bool quitRequested = m_state == State::kRunning && brpc::IsAskedToQuit();
    lock.unlock();
    if (quitRequested) {
        Stop();
    }
}

void WorkerApp::Stop()
{
    {
        std::unique_lock<bthread::Mutex> lock(m_lifecycleMutex);
        if (m_state == State::kCreated) {
            m_state = State::kStopped;
            m_lifecycleCondition.notify_all();
            return;
        }
        if (m_state == State::kStarting) {
            m_stopRequested = true;
            m_lifecycleCondition.wait(lock, [this]() { return m_state != State::kStarting; });
            return;
        }
        if (m_state == State::kStopping) {
            m_lifecycleCondition.wait(lock, [this]() { return m_state != State::kStopping; });
            return;
        }
        if (m_state == State::kStopped || m_state == State::kFailed) {
            return;
        }
        m_state = State::kStopping;
    }

    StartProgress progress;
    progress.serverStarted = true;
    progress.masterSessionStarted = true;
    progress.healthProbeStarted = true;
    progress.taskMonitorStarted = true;
    StopImpl(progress);
    {
        std::lock_guard<bthread::Mutex> lock(m_lifecycleMutex);
        m_state = State::kStopped;
        m_lifecycleCondition.notify_all();
    }
}

void WorkerApp::StopImpl(const StartProgress& progress)
{
    INFOLOG("Stopping...");

    // 步骤 0：关闭 Task RPC 准入，避免停止期间接受新任务
    if (m_taskRpc) {
        m_taskRpc->SetReady(false);
    }

    // 步骤 1：停止接收新请求，等待进行中请求完成（先停收口，再注销，避免竞态）
    if (m_rpcServer && progress.serverStarted) {
        m_rpcServer->Stop(0);
        m_rpcServer->Join();
        m_rpcServer.reset();
        INFOLOG("Worker RPC Server 已停止");
    } else {
        m_rpcServer.reset();
    }

    // 步骤 2：停止任务监控；停止期间发布的终态事件仍进入 MasterSession 队列
    if (progress.taskMonitorStarted) {
        m_taskService->Stop();
    }

    // 步骤 3：MasterSession 固定顺序停机（快照线程 → 事件刷新 → 注销 → 事件线程）
    if (progress.masterSessionStarted) {
        m_masterSession->Stop();
    }

    m_taskRpc.reset();
    m_taskService.reset();

    // 步骤 4：由 PluginService 清空实时目录与 Channel 池
    if (progress.healthProbeStarted) {
        m_pluginService.Stop();
    }

    INFOLOG("Worker 已停止");
}

WorkerApp::State WorkerApp::GetState() const
{
    std::lock_guard<bthread::Mutex> lock(m_lifecycleMutex);
    if (m_state == State::kStarting && m_stopRequested) {
        return State::kStopping;
    }
    return m_state;
}

void WorkerApp::RollbackStart(const StartProgress& progress)
{
    // 关闭 Task RPC 准入，避免回滚期间接受新任务
    if (m_taskRpc) {
        m_taskRpc->SetReady(false);
    }
    // 先关闭 RPC 入口并等待在途注册完成，再清理其回调目标，避免回滚期间并发访问已销毁状态。
    if (m_rpcServer && progress.serverStarted) {
        m_rpcServer->Stop(0);
        m_rpcServer->Join();
    }
    if (progress.taskMonitorStarted) {
        m_taskService->Stop();
    }
    // MasterSession 未启动时其 Stop() 为空操作；注册失败时不会触发注销。
    m_masterSession->Stop();
    m_rpcServer.reset();
    m_taskRpc.reset();
    m_taskService.reset();
    if (progress.healthProbeStarted) {
        m_pluginService.Stop();
    }
}

bool WorkerApp::ShouldFailStartStage(StartStage stage) const
{
    return m_failStartStage && m_failStartStage(stage);
}

bool WorkerApp::IsStopRequested() const
{
    std::lock_guard<bthread::Mutex> lock(m_lifecycleMutex);
    return m_stopRequested;
}

WorkerProcessConfig LoadWorkerProcessConfig(const std::filesystem::path& path)
{
    const YamlReader reader(path);
    WorkerProcessConfig config;
    auto& appOptions = config.appOptions;
    const auto fillMilliseconds = [&reader](const std::string& key, std::chrono::milliseconds* duration) {
        std::int64_t value = duration->count();
        reader.Fill(key, value);
        *duration = std::chrono::milliseconds(value);
    };
    reader.Fill("worker.master_control_address", appOptions.masterControlAddress);
    reader.Fill("worker.endpoint", appOptions.workerEndpoint);
    reader.Fill("worker.max_concurrency", appOptions.maxConcurrency);
    reader.Fill("worker.plugin_runtime_database_path", appOptions.pluginRuntimeDatabasePath);
    reader.Fill("worker.allowed_plugin_endpoint_hosts", appOptions.allowedPluginEndpointHosts);
    reader.Fill("worker.plugin_lease_ttl_ms", appOptions.pluginLeaseTtlMs);
    reader.Fill("worker.health_probe_interval_ms", appOptions.healthProbeIntervalMs);
    reader.Fill("worker.health_probe.rpc_timeout_ms", appOptions.healthProbeRpcTimeoutMs);
    reader.Fill("worker.health_probe.max_concurrency", appOptions.maxConcurrentHealthProbes);
    reader.Fill("worker.control_plane.rpc_timeout_ms", appOptions.masterSession.rpcTimeoutMs);
    fillMilliseconds("worker.master_session.snapshot_interval_ms", &appOptions.masterSession.snapshotInterval);
    fillMilliseconds("worker.master_session.event_flush_deadline_ms", &appOptions.masterSession.eventFlushDeadline);
    reader.Fill("worker.master_session.event_queue_capacity", appOptions.masterSession.eventQueueCapacity);
    fillMilliseconds("worker.master_session.event_retry_interval_ms", &appOptions.masterSession.eventRetryInterval);
    reader.Fill("worker.master_session.max_event_retries", appOptions.masterSession.maxEventRetries);
    reader.Fill("worker.plugin_rpc.connect_timeout_ms", appOptions.pluginChannel.connectTimeoutMs);
    reader.Fill("worker.plugin_rpc.timeout_ms", appOptions.pluginChannel.rpcTimeoutMs);
    reader.Fill("worker.plugin_rpc.max_retry", appOptions.pluginChannel.maxRetry);
    fillMilliseconds("worker.handshake.timeout_ms", &appOptions.pluginHandshake.timeout);
    fillMilliseconds("worker.task_monitor.poll_interval_ms", &appOptions.taskService.pollInterval);
    reader.Fill("worker.task_monitor.max_concurrency", appOptions.taskService.maxConcurrentPolls);
    reader.Fill("worker.task_monitor.max_queries_per_cycle", appOptions.taskService.maxPollsPerCycle);
    reader.Fill("worker.task_monitor.query_failure_threshold", appOptions.taskService.queryFailureThreshold);
    config.logging = log::LoadLogConfig(reader);

    if (appOptions.masterControlAddress.empty() || appOptions.workerEndpoint.empty() ||
        appOptions.maxConcurrency <= 0 || appOptions.pluginRuntimeDatabasePath.empty() ||
        appOptions.pluginLeaseTtlMs <= 0 || appOptions.healthProbeIntervalMs <= 0 ||
        appOptions.healthProbeRpcTimeoutMs <= 0 || appOptions.maxConcurrentHealthProbes == 0 ||
        appOptions.masterSession.rpcTimeoutMs <= 0 || appOptions.masterSession.snapshotInterval.count() <= 0 ||
        appOptions.masterSession.eventFlushDeadline.count() <= 0 || appOptions.masterSession.eventQueueCapacity == 0 ||
        appOptions.masterSession.eventRetryInterval.count() <= 0 || appOptions.pluginChannel.connectTimeoutMs <= 0 ||
        appOptions.pluginChannel.rpcTimeoutMs <= 0 || appOptions.pluginChannel.maxRetry < 0 ||
        appOptions.pluginHandshake.timeout.count() <= 0 || appOptions.taskService.pollInterval.count() <= 0 ||
        appOptions.taskService.maxConcurrentPolls == 0 || appOptions.taskService.maxPollsPerCycle == 0 ||
        appOptions.taskService.queryFailureThreshold == 0) {
        throw std::runtime_error("Worker 配置值无效");
    }
    return config;
}

}  // namespace dcp
