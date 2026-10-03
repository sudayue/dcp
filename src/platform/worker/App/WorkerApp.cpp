/**
 * @file WorkerApp.cpp
 * @brief Worker 进程应用层封装实现文件
 *
 * @section worker_app_impl_flow 启动流程
 *
 * 1. 构造 WorkerApp：创建本地业务组件，不触发网络请求
 * 2. Start()：启动 RPC Server、经 MasterSession 注册并启动后台上报
 * 3. RunUntilAskedToQuit()：阻塞运行直到退出信号
 * 4. Stop()：停止入口与状态生产者 → MasterSession 固定顺序停机
 *
 * @see dcp::WorkerApp
 */

#include "WorkerApp.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <exception>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <brpc/protocol.h>
#include <brpc/server.h>
#include <bthread/bthread.h>
#include <bthread/condition_variable.h>
#include <bthread/mutex.h>

#include "Identity/Uuid.h"
#include "Log/Log.h"
#include "Master/MasterSession.h"
#include "Net/Endpoint.h"
#include "Plugin/PluginClient.h"
#include "Plugin/PluginDirectory.h"
#include "Plugin/PluginRegistrationRpc.h"
#include "Plugin/PluginService.h"
#include "Task/TaskService.h"
#include "Task/WorkerExecutionRpc.h"
#include "plugin/PluginConstants.h"

namespace dcp {
struct WorkerApp::Impl
{
    Impl(const Options& options);
    ~Impl();
    bool Start();
    void Stop();
    void RunUntilAskedToQuit();
    State GetState() const;
    std::size_t PluginChannelCount() const;

    struct StartProgress
    {
        bool serverStarted = false;
        bool masterSessionStarted = false;
        bool healthProbeStarted = false;
        bool taskMonitorStarted = false;
    };

    /** @brief 执行唯一启动 owner 的分阶段启动事务 */
    bool StartImpl(StartProgress* progress);
    /** @brief 按已完成阶段逆序回滚启动事务 */
    void RollbackStart(const StartProgress& progress);
    /** @brief 按固定停机顺序释放完整运行态 */
    void StopImpl(const StartProgress& progress);
    /** @brief 判断测试故障注入是否命中指定阶段 */
    bool ShouldFailStartStage(StartStage stage) const;
    /** @brief 在线程安全状态锁下读取停止请求 */
    bool IsStopRequested() const;
    /** @brief 组装构造期固定回调的 PluginService 配置 */
    PluginServiceOptions BuildPluginServiceOptions(const Options& options);
    mutable bthread::Mutex m_lifecycleMutex;
    bthread::ConditionVariable m_lifecycleCondition;
    State m_state = State::kCreated;
    bool m_stopRequested = false;
    std::string m_masterControlAddress;                     ///< Master 地址
    std::string m_workerEndpoint;                           ///< Worker endpoint
    std::string m_workerInstanceId;                         ///< Worker 实例 ID（构造时生成，终生不变）
    std::vector<std::string> m_allowedPluginEndpointHosts;  ///< 允许反连的插件主机
    MasterSessionOptions m_masterSessionOptions;
    std::function<bool(StartStage)> m_failStartStage;

    PluginDirectory m_pluginDirectory;                         ///< Plugin 实例状态权威
    PluginClient m_pluginClient;                               ///< Plugin RPC 客户端
    PluginService m_pluginService;                             ///< Plugin 统一业务入口
    std::unique_ptr<PluginRegistrationRpc> m_registrationRpc;  ///< Plugin 注册 RPC 适配器
    std::unique_ptr<TaskService> m_taskService;                ///< Task 统一业务服务（拥有）
    std::unique_ptr<MasterSession> m_masterSession;  ///< Worker 到 Master 的统一控制面会话（拥有）
    std::atomic<MasterSession*> m_sessionTarget{nullptr};  ///< 业务回调转发目标（StartImpl 装配，Stop 后置空）
    std::unique_ptr<brpc::Server> m_rpcServer;             ///< RPC 服务器（拥有）
    std::unique_ptr<WorkerExecutionRpc> m_executionRpc;  ///< 异步执行 RPC 适配层（拥有）
};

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
    serviceOptions.maxTasks =
        static_cast<std::size_t>(options.maxConcurrency > 0 ? options.maxConcurrency : kDefaultWorkerMaxConcurrency);
    return serviceOptions;
}

PluginClientOptions MakePluginClientOptions(const WorkerApp::Options& options)
{
    PluginClientOptions clientOptions;
    clientOptions.connectTimeoutMs = options.pluginChannel.connectTimeoutMs;
    clientOptions.rpcTimeoutMs = options.pluginChannel.rpcTimeoutMs;
    clientOptions.probeTimeout = options.pluginChannel.probeTimeout;
    return clientOptions;
}

MasterSessionOptions MakeMasterSessionOptions(const WorkerApp::Options& options)
{
    MasterSessionOptions sessionOptions = options.masterSession;
    sessionOptions.masterAddress = options.masterControlAddress;
    sessionOptions.maxConcurrency = options.maxConcurrency > 0 ? options.maxConcurrency : kDefaultWorkerMaxConcurrency;
    return sessionOptions;
}

}  // namespace

PluginServiceOptions WorkerApp::Impl::BuildPluginServiceOptions(const Options& options)
{
    (void)options;
    PluginServiceOptions serviceOptions;
    serviceOptions.expirySweepInterval = std::chrono::seconds(1);
    // 唯一移除出口：心跳过期、实例替换、计算失败摘除与显式移除均经此清 Channel 缓存，
    // 按被移除实例的准确 endpoint + instanceId 匹配，旧实例的迟到事件不会误删新实例
    serviceOptions.removedCallback = [this](const worker::PluginRemoved& removed) {
        m_pluginClient.RemoveChannel(worker::PluginTarget{removed.instance.instanceId, removed.instance.rpcEndpoint});
    };
    serviceOptions.stoppingCallback = [this] { m_pluginClient.ClearChannels(); };
    serviceOptions.pluginsChangedCallback = [this]() {
        if (MasterSession* session = m_sessionTarget.load(std::memory_order_acquire)) {
            session->NotifyPluginsChanged();
        }
    };
    return serviceOptions;
}

/**
 * @brief 构造函数（使用 Options）
 */
WorkerApp::Impl::Impl(const Options& options)
    : m_masterControlAddress(options.masterControlAddress)
    , m_workerEndpoint(options.workerEndpoint)
    , m_workerInstanceId(GenerateUuidV4())
    , m_allowedPluginEndpointHosts(options.allowedPluginEndpointHosts)
    , m_masterSessionOptions(MakeMasterSessionOptions(options))
    , m_failStartStage(options.failStartStage)
    , m_pluginDirectory(PluginDirectoryOptions{std::chrono::milliseconds(options.pluginHeartbeatTimeoutMs), {}})
    , m_pluginClient(MakePluginClientOptions(options))
    , m_pluginService(BuildPluginServiceOptions(options), m_pluginDirectory,
                      [this](worker::PluginTarget target, execution_contract::ExecutionInvocation invocation,
                             worker::TimePoint deadline, execution_contract::ExecutionDone done) {
                          m_pluginClient.ExecuteAsync(std::move(target), std::move(invocation), deadline,
                                                      std::move(done));
                      })
    , m_registrationRpc(std::make_unique<PluginRegistrationRpc>(
          m_pluginService, [this](const std::string& endpoint) { return m_pluginClient.Probe(endpoint); }))
    , m_taskService(std::make_unique<TaskService>(MakeTaskServiceOptions(options), m_pluginService))
    , m_rpcServer()
{
}

WorkerApp::Impl::~Impl()
{
    // 兜底：确保异常退出路径（栈展开 / 忘记显式调 Stop()）也能释放 Worker 资源
    // Stop() 内部通过生命周期状态机保证幂等
    Stop();
    // 成员逆序析构前切断回调转发目标，杜绝析构期间的悬空转发
    m_sessionTarget.store(nullptr, std::memory_order_release);
}

bool WorkerApp::Impl::Start()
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

bool WorkerApp::Impl::StartImpl(StartProgress* progress)
{
    if (!ValidateEndpoints(m_masterControlAddress, m_workerEndpoint)) {
        return false;
    }

    m_registrationRpc->SetAllowedEndpointHosts(m_allowedPluginEndpointHosts);

    // 步骤 1：启动 RPC Server，同时暴露任务服务和插件注册服务。
    m_rpcServer = std::make_unique<brpc::Server>();
    m_executionRpc = std::make_unique<WorkerExecutionRpc>(*m_taskService, m_workerInstanceId);

    if (m_rpcServer->AddService(m_executionRpc.get(), brpc::SERVER_DOESNT_OWN_SERVICE) != 0) {
        ERRLOG("WorkerExecutionService 注册到 RPC Server 失败");
        return false;
    }

    if (m_rpcServer->AddService(m_registrationRpc.get(), brpc::SERVER_DOESNT_OWN_SERVICE) != 0) {
        ERRLOG("PluginRegistrationService v3 注册到 RPC Server 失败");
        return false;
    }

    brpc::ServerOptions serverOpts;
    // 计算容量由 TaskService 管理，控制面不共享计算槽。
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
    // 插件在 Worker 启动后自注册；Plugin 集合变化通过 ReportPlugins 上报，Master 按精确发布、操作和容量调度。
    m_masterSessionOptions.workerEndpoint = m_workerEndpoint;
    m_masterSessionOptions.workerInstanceId = m_workerInstanceId;
    m_masterSession = std::make_unique<MasterSession>(m_masterSessionOptions);
    m_sessionTarget.store(m_masterSession.get(), std::memory_order_release);
    if (ShouldFailStartStage(StartStage::kMasterSession) || !m_masterSession->Start(m_pluginService)) {
        ERRLOG("MasterSession 启动失败：master=%s", m_masterControlAddress.c_str());
        return false;
    }
    progress->masterSessionStarted = true;
    if (IsStopRequested()) {
        return false;
    }

    // 步骤 3：启动 Plugin 心跳超时清理与同步任务服务。
    if (ShouldFailStartStage(StartStage::kPluginExpiryMonitor) || !m_pluginService.Start()) {
        return false;
    }
    progress->healthProbeStarted = true;
    if (ShouldFailStartStage(StartStage::kTaskService) || !m_taskService->Start()) {
        return false;
    }
    progress->taskMonitorStarted = true;

    // 全部子模块就绪并注册后，才放行 Task RPC
    m_executionRpc->SetReady(true);
    return true;
}

void WorkerApp::Impl::RunUntilAskedToQuit()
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

void WorkerApp::Impl::Stop()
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

void WorkerApp::Impl::StopImpl(const StartProgress& progress)
{
    INFOLOG("Stopping...");

    // 步骤 0：关闭 Task RPC 准入，避免停止期间接受新任务
    if (m_executionRpc) {
        m_executionRpc->SetReady(false);
    }

    if (m_taskService) {
        m_taskService->Close();
    }

    // 先停止接收，再等待计算回调清理，最后排空全部协议 handler。
    if (m_rpcServer && progress.serverStarted) {
        m_rpcServer->Stop(0);
        if (progress.taskMonitorStarted) {
            m_taskService->Stop();
        }
        m_rpcServer->Join();
        m_rpcServer.reset();
        INFOLOG("Worker RPC Server 已停止");
    } else {
        m_rpcServer.reset();
    }

    if (!progress.serverStarted && progress.taskMonitorStarted) {
        m_taskService->Stop();
    }

    // 步骤 3：停止控制面上报。
    if (progress.masterSessionStarted && m_masterSession) {
        m_masterSession->Stop();
    }
    // 会话已停：后续业务通知直接丢弃，不再转发
    m_sessionTarget.store(nullptr, std::memory_order_release);

    // 步骤 4：停止健康探测并清空实时目录与 Channel 池。
    // 必须在 Impl 析构前完成：目录清空触发的 removedCallback 会访问 m_pluginClient，
    // 而 stoppingCallback 会调 ClearChannels；两者均仅依赖本 Impl 的成员生命周期
    if (progress.healthProbeStarted) {
        m_pluginService.Stop();
    }

    m_executionRpc.reset();
    m_taskService.reset();

    INFOLOG("Worker 已停止");
}

WorkerApp::State WorkerApp::Impl::GetState() const
{
    std::lock_guard<bthread::Mutex> lock(m_lifecycleMutex);
    if (m_state == State::kStarting && m_stopRequested) {
        return State::kStopping;
    }
    return m_state;
}

std::size_t WorkerApp::Impl::PluginChannelCount() const
{
    // PluginClient::ChannelCount 内部已加锁，无需再取生命周期锁
    return m_pluginClient.ChannelCount();
}

void WorkerApp::Impl::RollbackStart(const StartProgress& progress)
{
    // 关闭 Task RPC 准入，避免回滚期间接受新任务
    if (m_executionRpc) {
        m_executionRpc->SetReady(false);
    }
    // 先关闭 RPC 入口并等待在途注册完成，再清理其回调目标，避免回滚期间并发访问已销毁状态。
    if (m_rpcServer && progress.serverStarted) {
        m_rpcServer->Stop(0);
        if (progress.taskMonitorStarted) {
            m_taskService->Stop();
        }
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
    m_executionRpc.reset();
    m_taskService.reset();
}

bool WorkerApp::Impl::ShouldFailStartStage(StartStage stage) const
{
    return m_failStartStage && m_failStartStage(stage);
}

bool WorkerApp::Impl::IsStopRequested() const
{
    std::lock_guard<bthread::Mutex> lock(m_lifecycleMutex);
    return m_stopRequested;
}

WorkerApp::WorkerApp(const Options& options)
    : m_impl(std::make_unique<Impl>(options))
{
}
WorkerApp::~WorkerApp() = default;
bool WorkerApp::Start()
{
    // 大结果（≤256MB）需跨 brpc 传输：抬高全局 max_body_size（默认 64MB）；
    // protobuf 单消息流上限由 brpc 依据该值自动放开，无需单独设置
    constexpr auto kBrpcMaxBodySize = 512ull * 1024 * 1024;
    if (brpc::FLAGS_max_body_size < kBrpcMaxBodySize) {
        brpc::FLAGS_max_body_size = kBrpcMaxBodySize;
    }
    return m_impl->Start();
}

void WorkerApp::Stop()
{
    m_impl->Stop();
}

void WorkerApp::RunUntilAskedToQuit()
{
    m_impl->RunUntilAskedToQuit();
}

WorkerApp::State WorkerApp::GetState() const
{
    return m_impl->GetState();
}

std::size_t WorkerApp::PluginChannelCount() const
{
    return m_impl->PluginChannelCount();
}
}  // namespace dcp
