/**
 * @file WorkerApp.cpp
 * @brief Worker 进程应用层封装实现文件
 *
 * @section worker_app_impl_flow 启动流程
 *
 * 1. 构造 WorkerApp：创建 TaskExecutor、MasterControlClient
 * 2. Start()：连接 Master、启动 RPC Server、注册 Worker并启动后台上报
 * 3. RunUntilAskedToQuit()：阻塞运行直到退出信号
 * 4. Stop()：停止入口与状态生产者 → join 上报组件 → 注销 Worker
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
#include "Control/RegistrationRecovery.h"
#include "Identity/Uuid.h"
#include "Log/Log.h"

namespace dcp {

namespace {

TaskExecutorOptions MakeTaskExecutorOptions(const WorkerApp::Options& options)
{
    TaskExecutorOptions executorOptions;
    executorOptions.maxTasks = static_cast<std::size_t>(options.maxConcurrency > 0 ? options.maxConcurrency : 4);
    executorOptions.taskCoordinator = options.taskCoordinator;
    return executorOptions;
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

}  // namespace

/**
 * @brief 构造函数（使用 Options）
 */
WorkerApp::WorkerApp(const Options& options)
    : m_masterControlAddress(options.masterControlAddress),
      m_workerEndpoint(options.workerEndpoint),
      m_workerInstanceId(GenerateUuidV4()),
      m_maxConcurrency(options.maxConcurrency),
      m_pluginRuntimeDatabasePath(options.pluginRuntimeDatabasePath),
      m_allowedPluginEndpointHosts(options.allowedPluginEndpointHosts),
      m_snapshotReporterOptions(options.snapshotReporter),
      m_jobEventDispatcherOptions(options.jobEventDispatcher),
      m_failStartStage(options.failStartStage),
      m_pluginDirectory(PluginDirectoryOptions{std::chrono::milliseconds(options.pluginLeaseTtlMs), {}}),
      m_pluginClient(MakePluginClientOptions(options)),
      m_pluginService(MakePluginServiceOptions(options), m_pluginDirectory, m_pluginClient),
      m_registrationRpc(std::make_unique<PluginRegistrationRpc>(m_pluginService, options.pluginLeaseTtlMs)),
      m_taskExecutor(m_pluginService, MakeTaskExecutorOptions(options)),
      m_masterControlClient(options.masterControlClient),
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
    // 步骤 1：建立到 Master 的 RPC 连接
    if (!m_masterControlClient.Init(m_masterControlAddress)) {
        ERRLOG("调度客户端初始化失败：master=%s", m_masterControlAddress.c_str());
        return false;
    }
    if (IsStopRequested()) {
        return false;
    }

    // 装配回调
    m_pluginService.SetAlgorithmsChangedCallback([this]() { this->RefreshPluginSnapshot(); });
    m_taskExecutor.SetTaskLoadChangedCallback([this]() { this->RefreshLoadSnapshot(); });
    m_taskExecutor.SetTaskEventCallback([this](const WorkerTaskEvent& event) {
        if (m_jobEventDispatcher) {
            m_jobEventDispatcher->Enqueue(event);
        }
    });
    m_registrationRpc->SetAllowedEndpointHosts(m_allowedPluginEndpointHosts);

    // 插件在 Worker 启动后自注册；能力变化通过快照上报，Master 按 route_key 调度。
    auto makeRegisterRequest = [&](const std::string& endpoint) {
        dcp::v1::RegisterWorkerRequest req;
        req.set_endpoint(endpoint);
        req.set_worker_instance_id(m_workerInstanceId);
        return req;
    };

    const int maxConcurrency = m_maxConcurrency > 0 ? m_maxConcurrency : 4;

    // 步骤 2：启动 RPC Server，同时暴露任务服务和插件注册服务。
    m_rpcServer.reset(new brpc::Server());
    m_taskService.reset(new TaskService(&m_taskExecutor, m_workerInstanceId));

    if (m_rpcServer->AddService(m_taskService.get(), brpc::SERVER_DOESNT_OWN_SERVICE) != 0) {
        ERRLOG("TaskService 注册到 RPC Server 失败");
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

    m_snapshotState = std::make_unique<SnapshotState>(m_workerEndpoint, m_workerInstanceId);
    RefreshPluginSnapshot();
    RefreshLoadSnapshot();
    m_snapshotReporter = std::make_unique<SnapshotReporter>(
        m_workerEndpoint, m_workerInstanceId, m_snapshotReporterOptions,
        [this]() { return m_snapshotState->Capture(); },
        [this](const dcp::v1::RegisterWorkerRequest& request, dcp::v1::RegisterWorkerResponse* response) {
            m_masterControlClient.RegisterWorker(request, response);
        },
        [this](const dcp::v1::ReportWorkerSnapshotRequest& request, dcp::v1::ReportWorkerSnapshotResponse* response) {
            m_masterControlClient.ReportWorkerSnapshot(request, response);
        });
    m_snapshotReporter->SetPermanentFailureCallback([this](const std::string& message) {
        ERRLOG("Worker 快照被永久拒绝: endpoint=%s message=%s", m_workerEndpoint.c_str(), message.c_str());
        brpc::AskToQuit();
    });
    m_snapshotReporter->SetMasterEpochCallback([this](const std::string& masterEpoch) {
        if (masterEpoch != m_masterEpoch) {
            INFOLOG("Master epoch 已更新: old=%s new=%s", m_masterEpoch.c_str(), masterEpoch.c_str());
            m_masterEpoch = masterEpoch;
        }
    });
    m_jobEventDispatcher = std::make_unique<JobEventDispatcher>(
        m_workerEndpoint, m_workerInstanceId, m_jobEventDispatcherOptions,
        [this](const dcp::v1::ReportJobEventRequest& request, dcp::v1::ReportJobEventResponse* response,
               std::chrono::milliseconds timeout) {
            m_masterControlClient.ReportJobEvent(request, response, static_cast<int>(timeout.count()));
        });

    // 步骤 3：用真实监听地址向 Master 注册 Worker（server 已 listen，地址必定可达）
    dcp::v1::RegisterWorkerResponse regResp;
    m_masterControlClient.RegisterWorker(makeRegisterRequest(m_workerEndpoint), &regResp);
    if (regResp.code() != 0) {
        ERRLOG("Worker 注册失败：endpoint=%s message=%s", m_workerEndpoint.c_str(), regResp.message().c_str());
        return false;
    }
    progress->registered = true;
    m_masterEpoch = regResp.master_epoch();

    if (ShouldFailStartStage(StartStage::kSnapshotReporter) || !m_snapshotReporter->Start()) {
        ERRLOG("Worker 快照上报器启动失败");
        return false;
    }
    progress->snapshotReporterStarted = true;
    if (ShouldFailStartStage(StartStage::kJobEventDispatcher) || !m_jobEventDispatcher->Start()) {
        ERRLOG("Worker 任务事件投递器启动失败");
        return false;
    }
    progress->jobEventDispatcherStarted = true;

    // 启动健康探测（层 3）：清理崩溃且永不重注册的插件残留路由
    if (ShouldFailStartStage(StartStage::kHealthProbe) || !m_pluginService.Start()) {
        return false;
    }
    progress->healthProbeStarted = true;
    if (ShouldFailStartStage(StartStage::kTaskMonitor) || !m_taskExecutor.Start()) {
        return false;
    }
    progress->taskMonitorStarted = true;

    // 触发一次启动全量补报（覆盖 Master 后启动 / 重启后 Worker 无事件驱动的窗口）
    m_snapshotReporter->Notify();

    // 全部子模块就绪并注册后，才放行 Task RPC
    m_taskService->SetReady(true);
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
    progress.registered = true;
    progress.snapshotReporterStarted = true;
    progress.jobEventDispatcherStarted = true;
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
    if (m_taskService) {
        m_taskService->SetReady(false);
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

    if (progress.taskMonitorStarted) {
        m_taskExecutor.Stop();
    }
    ClearProducerCallbacks();
    if (m_jobEventDispatcher && progress.jobEventDispatcherStarted) {
        m_jobEventDispatcher->Stop();
    }
    if (m_snapshotReporter && progress.snapshotReporterStarted) {
        m_snapshotReporter->Stop();
    }

    // Reporter 已 join，注销之后不会再发生恢复注册或快照上报。
    if (progress.registered) {
        dcp::v1::UnregisterWorkerRequest unregReq;
        unregReq.set_endpoint(m_workerEndpoint);
        unregReq.set_worker_instance_id(m_workerInstanceId);
        dcp::v1::UnregisterWorkerResponse unregResp;
        m_masterControlClient.UnregisterWorker(unregReq, &unregResp);
        if (unregResp.code() == 0) {
            INFOLOG("Worker 注销成功");
        } else {
            WARNLOG("Worker 注销失败：%s", unregResp.message().c_str());
        }
    }

    // 步骤 4：销毁 TaskService
    m_taskService.reset();
    m_jobEventDispatcher.reset();
    m_snapshotReporter.reset();
    m_snapshotState.reset();

    // 步骤 5：由 PluginService 清空实时目录与 Channel 池（TaskExecutor 已在步骤 2 停止）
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
    if (m_taskService) {
        m_taskService->SetReady(false);
    }
    // 先关闭 RPC 入口并等待在途注册完成，再清理其回调目标，避免回滚期间并发访问已销毁状态。
    if (m_rpcServer && progress.serverStarted) {
        m_rpcServer->Stop(0);
        m_rpcServer->Join();
    }
    if (progress.taskMonitorStarted) {
        m_taskExecutor.Stop();
    }
    ClearProducerCallbacks();
    if (m_jobEventDispatcher && progress.jobEventDispatcherStarted) {
        m_jobEventDispatcher->Stop();
    }
    if (m_snapshotReporter && progress.snapshotReporterStarted) {
        m_snapshotReporter->Stop();
    }
    if (progress.registered) {
        dcp::v1::UnregisterWorkerRequest request;
        request.set_endpoint(m_workerEndpoint);
        request.set_worker_instance_id(m_workerInstanceId);
        dcp::v1::UnregisterWorkerResponse response;
        m_masterControlClient.UnregisterWorker(request, &response);
    }
    m_rpcServer.reset();
    m_taskService.reset();
    m_jobEventDispatcher.reset();
    m_snapshotReporter.reset();
    m_snapshotState.reset();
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

void WorkerApp::ClearProducerCallbacks()
{
    m_pluginService.SetAlgorithmsChangedCallback({});
    m_pluginService.SetRemovedCallback({});
    m_taskExecutor.SetTaskLoadChangedCallback({});
    m_taskExecutor.SetTaskEventCallback({});
}

void WorkerApp::RefreshPluginSnapshot()
{
    if (!m_snapshotState) {
        return;
    }
    auto projection = m_pluginService.CaptureProjection();
    std::vector<dcp::v1::PluginInstanceSnapshot> plugins;
    std::vector<std::string> routeKeys;
    for (const auto& instance : projection.plugins) {
        dcp::v1::PluginInstanceSnapshot snapshot;
        const std::string routeKey = PluginDirectory::BuildRouteKey(instance.descriptor);
        snapshot.set_route_key(routeKey);
        snapshot.set_instance_id(instance.instanceId);
        snapshot.set_advertised_endpoint(instance.rpcEndpoint);
        snapshot.set_process_id(instance.processId);
        snapshot.mutable_plugin_descriptor()->set_plugin_id(instance.descriptor.pluginId);
        snapshot.mutable_plugin_descriptor()->set_contract_digest(instance.descriptor.contractDigest);
        if (instance.descriptor.kind == worker::PluginKind::kHost) {
            snapshot.mutable_plugin_descriptor()->set_type(dcp::v1::PLUGIN_TYPE_HOST);
            for (const auto& cap : instance.descriptor.capabilities) {
                snapshot.mutable_plugin_descriptor()->mutable_host()->add_capabilities(cap);
            }
        } else {
            snapshot.mutable_plugin_descriptor()->set_type(dcp::v1::PLUGIN_TYPE_MODEL);
            if (!instance.descriptor.modelInfoJson.empty()) {
                snapshot.mutable_plugin_descriptor()->mutable_model()->set_model_info_json(
                    instance.descriptor.modelInfoJson);
            }
        }
        if (!instance.descriptor.modelInfoJson.empty()) {
            snapshot.set_model_info_json(instance.descriptor.modelInfoJson);
        }
        plugins.push_back(std::move(snapshot));
        routeKeys.push_back(routeKey);
    }
    std::sort(routeKeys.begin(), routeKeys.end());
    routeKeys.erase(std::unique(routeKeys.begin(), routeKeys.end()), routeKeys.end());
    if (m_snapshotState->UpdatePlugins(projection.generation, std::move(plugins), std::move(routeKeys)) &&
        m_snapshotReporter) {
        m_snapshotReporter->Notify();
    }
}

void WorkerApp::RefreshLoadSnapshot()
{
    if (!m_snapshotState) {
        return;
    }
    if (m_snapshotState->UpdateLoad(m_taskExecutor.CaptureLoadSnapshot()) && m_snapshotReporter) {
        m_snapshotReporter->Notify();
    }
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
    reader.Fill("worker.control_plane.connect_timeout_ms", appOptions.masterControlClient.connectTimeoutMs);
    reader.Fill("worker.control_plane.rpc_timeout_ms", appOptions.masterControlClient.rpcTimeoutMs);
    reader.Fill("worker.control_plane.max_retry", appOptions.masterControlClient.maxRetry);
    reader.Fill("worker.control_plane.health_check_timeout_ms", appOptions.masterControlClient.healthCheckTimeoutMs);
    reader.Fill("worker.plugin_rpc.connect_timeout_ms", appOptions.pluginChannel.connectTimeoutMs);
    reader.Fill("worker.plugin_rpc.timeout_ms", appOptions.pluginChannel.rpcTimeoutMs);
    reader.Fill("worker.plugin_rpc.max_retry", appOptions.pluginChannel.maxRetry);
    fillMilliseconds("worker.handshake.timeout_ms", &appOptions.pluginHandshake.timeout);
    fillMilliseconds("worker.task_monitor.poll_interval_ms", &appOptions.taskCoordinator.pollInterval);
    reader.Fill("worker.task_monitor.max_concurrency", appOptions.taskCoordinator.maxConcurrentPolls);
    reader.Fill("worker.task_monitor.max_queries_per_cycle", appOptions.taskCoordinator.maxPollsPerCycle);
    reader.Fill("worker.task_monitor.query_failure_threshold", appOptions.taskCoordinator.queryFailureThreshold);
    fillMilliseconds("worker.snapshot_reporter.debounce_ms", &appOptions.snapshotReporter.debounce);
    fillMilliseconds("worker.snapshot_reporter.heartbeat_interval_ms", &appOptions.snapshotReporter.heartbeatInterval);
    fillMilliseconds("worker.snapshot_reporter.initial_backoff_ms", &appOptions.snapshotReporter.initialBackoff);
    fillMilliseconds("worker.snapshot_reporter.max_backoff_ms", &appOptions.snapshotReporter.maxBackoff);
    reader.Fill("worker.job_event_dispatcher.max_pending_jobs", appOptions.jobEventDispatcher.maxPendingJobs);
    fillMilliseconds("worker.job_event_dispatcher.retry_delay_ms", &appOptions.jobEventDispatcher.retryDelay);
    fillMilliseconds("worker.job_event_dispatcher.rpc_timeout_ms", &appOptions.jobEventDispatcher.rpcTimeout);
    fillMilliseconds("worker.job_event_dispatcher.stop_flush_budget_ms",
                     &appOptions.jobEventDispatcher.stopFlushBudget);
    config.logging = log::LoadLogConfig(reader);

    if (appOptions.masterControlAddress.empty() || appOptions.workerEndpoint.empty() ||
        appOptions.maxConcurrency <= 0 || appOptions.pluginRuntimeDatabasePath.empty() ||
        appOptions.pluginLeaseTtlMs <= 0 || appOptions.healthProbeIntervalMs <= 0 ||
        appOptions.healthProbeRpcTimeoutMs <= 0 || appOptions.maxConcurrentHealthProbes == 0 ||
        appOptions.masterControlClient.connectTimeoutMs <= 0 || appOptions.masterControlClient.rpcTimeoutMs <= 0 ||
        appOptions.masterControlClient.maxRetry < 0 || appOptions.masterControlClient.healthCheckTimeoutMs <= 0 ||
        appOptions.pluginChannel.connectTimeoutMs <= 0 || appOptions.pluginChannel.rpcTimeoutMs <= 0 ||
        appOptions.pluginChannel.maxRetry < 0 || appOptions.pluginHandshake.timeout.count() <= 0 ||
        appOptions.taskCoordinator.pollInterval.count() <= 0 || appOptions.taskCoordinator.maxConcurrentPolls == 0 ||
        appOptions.taskCoordinator.maxPollsPerCycle == 0 || appOptions.taskCoordinator.queryFailureThreshold == 0 ||
        appOptions.snapshotReporter.debounce.count() < 0 ||
        appOptions.snapshotReporter.heartbeatInterval.count() <= 0 ||
        appOptions.snapshotReporter.initialBackoff.count() <= 0 ||
        appOptions.snapshotReporter.maxBackoff < appOptions.snapshotReporter.initialBackoff ||
        appOptions.jobEventDispatcher.maxPendingJobs == 0 || appOptions.jobEventDispatcher.retryDelay.count() <= 0 ||
        appOptions.jobEventDispatcher.rpcTimeout.count() <= 0 ||
        appOptions.jobEventDispatcher.stopFlushBudget.count() <= 0 ||
        appOptions.jobEventDispatcher.rpcTimeout > appOptions.jobEventDispatcher.stopFlushBudget) {
        throw std::runtime_error("Worker 配置值无效");
    }
    return config;
}

}  // namespace dcp
