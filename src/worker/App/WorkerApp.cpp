/**
 * @file WorkerApp.cpp
 * @brief Worker 进程应用层封装实现文件
 *
 * @section worker_app_impl_flow 启动流程
 *
 * 1. 构造 WorkerApp：创建本地业务组件，不触发网络请求
 * 2. Start()：启动 RPC Server、经 MasterSession 注册并启动后台上报
 * 3. RunUntilAskedToQuit()：阻塞运行直到退出信号
 * 4. Stop()：停止入口与状态生产者 → MasterSession 固定顺序停机（含注销）
 *
 * @see dcp::WorkerApp
 */

#include "WorkerApp.h"

#include <algorithm>
#include <exception>
#include <utility>

#include <brpc/server.h>
#include <bthread/bthread.h>

#include "Identity/Uuid.h"
#include "Log/Log.h"
#include "Net/Endpoint.h"

namespace dcp {

namespace {

bool ValidateEndpoints(const std::string& masterControlAddress, const std::string& workerEndpoint)
{
    try {
        net::RequireFixed("Master 控制 endpoint", masterControlAddress);
        net::RequireFixed("Worker endpoint", workerEndpoint);
        return true;
    } catch (const std::exception& error) {
        ERRLOG("Worker endpoint 配置无效: %s", error.what());
        return false;
    }
}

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

MasterSessionOptions MakeMasterSessionOptions(const WorkerApp::Options& options)
{
    MasterSessionOptions sessionOptions = options.masterSession;
    sessionOptions.masterAddress = options.masterControlAddress;
    sessionOptions.maxConcurrency = options.maxConcurrency > 0 ? options.maxConcurrency : 4;
    // 停机终态保留区不变式：PrepareStop 后仅既有活动绑定（≤ maxTasks）能产生终态，
    // 保留区 ≥ maxTasks 时全部停机终态必然可入队；队列硬上限随之归一化。
    const std::size_t maxTasks = static_cast<std::size_t>(options.maxConcurrency > 0 ? options.maxConcurrency : 4);
    sessionOptions.terminalEventReserve = maxTasks;
    if (sessionOptions.eventQueueCapacity < 2 * maxTasks) {
        sessionOptions.eventQueueCapacity = 2 * maxTasks;
    }
    return sessionOptions;
}

}  // namespace

PluginServiceOptions WorkerApp::BuildPluginServiceOptions(const Options& options)
{
    PluginServiceOptions serviceOptions;
    serviceOptions.probeInterval = std::chrono::milliseconds(options.healthProbeIntervalMs);
    serviceOptions.failureThreshold = 2;
    serviceOptions.leaseCleanupInterval = std::chrono::seconds(1);
    // 构造期固定接线：插件移除联动 TaskService，能力变化通知 MasterSession 快照
    serviceOptions.removedCallback = [this](const worker::PluginRemoved& removed) {
        if (m_taskService) {
            m_taskService->OnPluginRemoved(removed);
        }
    };
    serviceOptions.algorithmsChangedCallback = [this]() {
        if (MasterSession* session = m_sessionTarget.load(std::memory_order_acquire)) {
            session->NotifyPluginsChanged();
        }
    };
    return serviceOptions;
}

TaskServiceCallbacks WorkerApp::BuildTaskServiceCallbacks()
{
    TaskServiceCallbacks callbacks;
    callbacks.taskEvent = [this](const WorkerTaskEvent& event) {
        if (MasterSession* session = m_sessionTarget.load(std::memory_order_acquire)) {
            if (session->Publish(event) == MasterSession::PublishAdmission::kRejected) {
                WARNLOG("任务事件被会话拒绝：job=%s state=%d", event.jobId.c_str(), static_cast<int>(event.state));
            }
        }
    };
    callbacks.taskLoadChanged = [this]() {
        if (MasterSession* session = m_sessionTarget.load(std::memory_order_acquire)) {
            session->NotifySnapshot();
        }
    };
    return callbacks;
}

/**
 * @brief 构造函数（使用 Options）
 */
WorkerApp::WorkerApp(const Options& options)
    : m_masterControlAddress(options.masterControlAddress),
      m_workerEndpoint(options.workerEndpoint),
      m_workerInstanceId(GenerateUuidV4()),
      m_maxConcurrency(options.maxConcurrency),
      m_allowedPluginEndpointHosts(options.allowedPluginEndpointHosts),
      m_masterSessionOptions(MakeMasterSessionOptions(options)),
      m_failStartStage(options.failStartStage),
      m_pluginDirectory(PluginDirectoryOptions{std::chrono::milliseconds(options.pluginLeaseTtlMs), {}}),
      m_pluginClient(MakePluginClientOptions(options)),
      m_pluginService(BuildPluginServiceOptions(options), m_pluginDirectory, m_pluginClient),
      m_registrationRpc(std::make_unique<PluginRegistrationRpc>(m_pluginService, options.pluginLeaseTtlMs)),
      m_registrationV2Rpc(std::make_unique<PluginRegistrationV2Rpc>(
          m_pluginService, [this](const std::string& endpoint) { return m_pluginClient.Probe(endpoint); })),
      m_taskService(
          std::make_unique<TaskService>(MakeTaskServiceOptions(options), m_pluginService, BuildTaskServiceCallbacks())),
      m_rpcServer()
{
}

WorkerApp::~WorkerApp()
{
    // 兜底：确保异常退出路径（栈展开 / 忘记显式调 Stop()）也能向 Master 注销
    // Stop() 内部通过生命周期状态机保证幂等
    Stop();
    // 成员逆序析构前切断回调转发目标，杜绝析构期间的悬空转发
    m_sessionTarget.store(nullptr, std::memory_order_release);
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
    bool started = false;
    try {
        started = StartImpl(&progress);
    } catch (const std::exception& error) {
        ERRLOG("Worker 启动异常：%s", error.what());
    } catch (...) {
        ERRLOG("Worker 启动发生未知异常");
    }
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
    if (!ValidateEndpoints(m_masterControlAddress, m_workerEndpoint)) {
        return false;
    }

    m_registrationRpc->SetAllowedEndpointHosts(m_allowedPluginEndpointHosts);
    m_registrationV2Rpc->SetAllowedEndpointHosts(m_allowedPluginEndpointHosts);

    const int maxConcurrency = m_maxConcurrency > 0 ? m_maxConcurrency : 4;

    // 步骤 1：启动 RPC Server，同时暴露任务服务和插件注册服务。
    m_rpcServer.reset(new brpc::Server());
    m_taskRpc.reset(new TaskRpc(m_taskService.get(), m_workerInstanceId));
    m_taskV2Rpc = std::make_unique<WorkerExecutionV2Rpc>(m_taskService.get(), m_workerInstanceId);

    if (m_rpcServer->AddService(m_taskRpc.get(), brpc::SERVER_DOESNT_OWN_SERVICE) != 0) {
        ERRLOG("TaskRpc 注册到 RPC Server 失败");
        return false;
    }

    if (m_rpcServer->AddService(m_taskV2Rpc.get(), brpc::SERVER_DOESNT_OWN_SERVICE) != 0) {
        ERRLOG("WorkerExecutionV2Service 注册到 RPC Server 失败");
        return false;
    }

    if (m_rpcServer->AddService(m_registrationRpc.get(), brpc::SERVER_DOESNT_OWN_SERVICE) != 0) {
        ERRLOG("PluginRegistryService 注册到 RPC Server 失败");
        return false;
    }

    if (m_rpcServer->AddService(m_registrationV2Rpc.get(), brpc::SERVER_DOESNT_OWN_SERVICE) != 0) {
        ERRLOG("PluginRegistrationService v2 注册到 RPC Server 失败");
        return false;
    }

    brpc::ServerOptions serverOpts;
    serverOpts.max_concurrency = maxConcurrency;
    // 只绑定启动前已确定的固定 endpoint；生产路径禁止端口 0。
    if (m_rpcServer->Start(m_workerEndpoint.c_str(), &serverOpts) != 0) {
        ERRLOG("Worker RPC Server 启动失败：%s", m_workerEndpoint.c_str());
        return false;
    }
    progress->serverStarted = true;

    INFOLOG("RPC server started on fixed endpoint: %s", m_workerEndpoint.c_str());
    if (IsStopRequested()) {
        return false;
    }

    // 步骤 2：以配置中的固定 endpoint 与实例 ID 构造 MasterSession，注册并启动后台上报。
    // 插件在 Worker 启动后自注册；能力变化通过快照上报，Master 按 route_key 调度。
    m_masterSessionOptions.workerEndpoint = m_workerEndpoint;
    m_masterSessionOptions.workerInstanceId = m_workerInstanceId;
    m_masterSession = std::make_unique<MasterSession>(m_masterSessionOptions);
    m_sessionTarget.store(m_masterSession.get(), std::memory_order_release);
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
    m_taskV2Rpc->SetReady(true);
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
    if (m_taskV2Rpc) {
        m_taskV2Rpc->SetReady(false);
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

    // 步骤 2：MasterSession 先进入停机刷新阶段（停快照线程、开放终态保留区），
    // 使随后 TaskService.Stop 产生的活动任务终态必然可入队
    if (progress.masterSessionStarted && m_masterSession) {
        m_masterSession->PrepareStop();
    }

    // 步骤 3：停止任务监控；产生的全部终态事件经保留区进入 MasterSession 队列
    if (progress.taskMonitorStarted) {
        m_taskService->Stop();
    }

    // 步骤 4：MasterSession 最终停机（事件刷新 → 注销 → 事件线程 join）
    if (progress.masterSessionStarted && m_masterSession) {
        m_masterSession->Stop();
    }
    // 会话已停：后续业务通知直接丢弃，不再转发
    m_sessionTarget.store(nullptr, std::memory_order_release);

    // 步骤 4：停止健康探测并清空实时目录与 Channel 池。
    // 必须在 TaskService 释放前完成：目录清空触发的移除回调仍可能访问 TaskService。
    if (progress.healthProbeStarted) {
        m_pluginService.Stop();
    }

    m_taskRpc.reset();
    m_taskV2Rpc.reset();
    m_taskService.reset();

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
    if (m_taskV2Rpc) {
        m_taskV2Rpc->SetReady(false);
    }
    // 先关闭 RPC 入口并等待在途注册完成，再清理其回调目标，避免回滚期间并发访问已销毁状态。
    if (m_rpcServer && progress.serverStarted) {
        m_rpcServer->Stop(0);
        m_rpcServer->Join();
    }
    if (progress.taskMonitorStarted) {
        m_taskService->Stop();
    }
    // MasterSession 未构造或未启动时其 Stop() 为空操作；注册失败时不会触发注销。
    if (m_masterSession) {
        m_masterSession->Stop();
    }
    m_sessionTarget.store(nullptr, std::memory_order_release);
    // 先停健康探测（join 健康线程），再释放 TaskService：目录清空回调仍可能访问它。
    if (progress.healthProbeStarted) {
        m_pluginService.Stop();
    }
    m_rpcServer.reset();
    m_taskRpc.reset();
    m_taskV2Rpc.reset();
    m_taskService.reset();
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

}  // namespace dcp
