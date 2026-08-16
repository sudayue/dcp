/**
 * @file MasterSession.cpp
 * @brief Worker 到 Master 的统一控制面会话实现
 *
 * 收敛注册、快照上报与任务事件投递三条链路：
 * - 注册/注销在 Start()/Stop() 中同步执行
 * - 快照由独立 bthread 周期捕获并上报，NOT_FOUND 时条件恢复注册
 * - 事件由独立 bthread 异步投递，Publish 调用方永不阻塞于 RPC
 */

#include "MasterSession.h"

#include <algorithm>
#include <cerrno>
#include <exception>
#include <map>
#include <utility>

#include <brpc/controller.h>

#include "Identity/Uuid.h"
#include "Log/Log.h"
#include "Plugin/PluginDirectory.h"
#include "Plugin/PluginService.h"
#include "Protocol/StructJson.h"
#include "Task/TaskService.h"

namespace dcp {
namespace {

constexpr char kMasterHealthCheckPath[] = "/health";
constexpr char kBrpcProtocol[] = "baidu_std";
constexpr int kChannelConnectTimeoutMs = 1000;               ///< Master Channel 建连超时
constexpr int kChannelMaxRetry = 3;                          ///< Master Channel 自动重试次数
constexpr int kHealthCheckTimeoutMs = 500;                   ///< Master Channel 健康检查超时
constexpr int kSchedulerUnavailableCode = 2002;              ///< 传输失败时的兼容业务码
constexpr int kSnapshotBackoffMultiplier = 8;                ///< 快照退避相对上报周期的倍数上限
constexpr std::chrono::milliseconds kFlushPollInterval{20};  ///< 停机刷新等待轮询间隔

/**
 * @brief 将内部 TaskExecutionState 映射为协议层 JobState
 */
dcp::v1::JobState MapToProtoJobState(TaskExecutionState state)
{
    switch (state) {
        case TaskExecutionState::kPending:
            return dcp::v1::JOB_STATE_PENDING;
        case TaskExecutionState::kRunning:
            return dcp::v1::JOB_STATE_RUNNING;
        case TaskExecutionState::kSucceeded:
            return dcp::v1::JOB_STATE_SUCCEEDED;
        case TaskExecutionState::kFailed:
            return dcp::v1::JOB_STATE_FAILED;
        case TaskExecutionState::kUnspecified:
        default:
            return dcp::v1::JOB_STATE_UNSPECIFIED;
    }
}

}  // namespace

MasterSession::MasterSession(MasterSessionOptions options)
    : m_options(std::move(options)),
      m_instanceId(m_options.workerInstanceId.empty() ? GenerateUuidV4() : m_options.workerInstanceId)
{
    m_options.maxConcurrency = std::max(1, m_options.maxConcurrency);
    m_options.snapshotInterval = std::max(std::chrono::milliseconds(1), m_options.snapshotInterval);
    m_options.eventFlushDeadline = std::max(std::chrono::milliseconds(1), m_options.eventFlushDeadline);
    m_options.eventQueueCapacity = std::max<std::size_t>(1, m_options.eventQueueCapacity);
    m_options.eventRetryInterval = std::max(std::chrono::milliseconds(1), m_options.eventRetryInterval);
    m_options.rpcTimeoutMs = std::max(1, m_options.rpcTimeoutMs);
    // 保留区归一化：缺省取 maxConcurrency，且始终小于队列硬上限
    const std::size_t reserve = m_options.terminalEventReserve > 0 ? m_options.terminalEventReserve
                                                                   : static_cast<std::size_t>(m_options.maxConcurrency);
    m_options.terminalEventReserve = std::min(reserve, m_options.eventQueueCapacity - 1);
}

MasterSession::~MasterSession()
{
    Stop();
}

const std::string& MasterSession::InstanceId() const noexcept
{
    return m_instanceId;
}

std::string MasterSession::MasterEpoch() const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_masterEpoch;
}

std::uint64_t MasterSession::DroppedEventCount() const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_droppedEvents;
}

bool MasterSession::Start(PluginService& plugins, TaskService& tasks)
{
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        if (m_phase != SessionPhase::kCreated) {
            return false;
        }
    }
    m_plugins = &plugins;
    m_tasks = &tasks;

    // 步骤 1：建立到 Master 的 RPC 连接
    if (!InitChannel()) {
        ERRLOG("MasterSession 无法初始化到 Master 的 brpc Channel：%s", m_options.masterAddress.c_str());
        return false;
    }

    // 步骤 2：通过 v2 控制面注册 Worker；Master 会反向 Probe 当前实例与 capacity。
    dcp::master::v2::RegisterWorkerRequest request;
    request.set_endpoint(m_options.workerEndpoint);
    request.set_instance_id(m_instanceId);
    request.set_capacity(static_cast<std::uint32_t>(m_options.maxConcurrency));
    dcp::master::v2::RegisterWorkerResponse response;
    CallRegisterWorkerV2(request, &response);
    if (!response.success()) {
        ERRLOG("Worker 注册失败：endpoint=%s message=%s", m_options.workerEndpoint.c_str(), response.message().c_str());
        return false;
    }
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        m_registered = true;
        m_pluginReportDirty = true;
    }
    INFOLOG("Worker 已注册：endpoint=%s instance=%s", m_options.workerEndpoint.c_str(), m_instanceId.c_str());

    // 步骤 3：业务侧回调由 WorkerApp 在服务构造期固定接线，此处仅保存快照数据源

    // 步骤 4：启动事件投递与快照上报后台 bthread
    bool eventStarted = false;
    bool snapshotStarted = false;
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        eventStarted = bthread_start_background(&m_eventThread, nullptr, &MasterSession::EventRoutine, this) == 0;
        if (eventStarted) {
            snapshotStarted =
                bthread_start_background(&m_snapshotThread, nullptr, &MasterSession::SnapshotRoutine, this) == 0;
            if (snapshotStarted) {
                m_phase = SessionPhase::kRunning;
                m_snapshotCondition.notify_all();
            } else {
                // 唤醒事件线程进入最终停机（队列为空，立即退出）以便锁外 join
                m_phase = SessionPhase::kDraining;
                m_flushDeadline = std::chrono::steady_clock::now();
                m_eventCondition.notify_all();
            }
        }
    }
    if (snapshotStarted) {
        return true;
    }

    // 失败路径：回滚已启动线程与注册
    if (!eventStarted) {
        ERRLOG("MasterSession 事件投递线程启动失败");
    } else {
        ERRLOG("MasterSession 快照上报线程启动失败");
        bthread_join(m_eventThread, nullptr);
        m_eventThread = 0;
    }
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        m_droppedEvents += m_pendingByJob.size();
        m_pendingByJob.clear();
        m_eventOrder.clear();
        m_retryCountByJob.clear();
        m_registered = false;
        m_phase = SessionPhase::kCreated;
    }
    dcp::v1::UnregisterWorkerRequest unregisterRequest;
    unregisterRequest.set_endpoint(m_options.workerEndpoint);
    unregisterRequest.set_worker_instance_id(m_instanceId);
    dcp::v1::UnregisterWorkerResponse unregisterResponse;
    CallUnregisterWorker(unregisterRequest, &unregisterResponse);
    return false;
}

MasterSession::PublishAdmission MasterSession::Publish(const WorkerTaskEvent& event)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    // kDraining/kStopped/kCreated 一律拒绝；kPreparingStop 仅终态准入（保留区开放）
    const bool stoppingPhase = m_phase == SessionPhase::kPreparingStop;
    if (m_phase != SessionPhase::kRunning && !stoppingPhase) {
        ++m_droppedEvents;
        return PublishAdmission::kRejected;
    }
    if (stoppingPhase && !IsTerminal(event.state)) {
        ++m_droppedEvents;
        return PublishAdmission::kRejected;
    }
    const auto existing = m_pendingByJob.find(event.jobId);
    if (existing != m_pendingByJob.end()) {
        // 按 Job 合并（在途事件同样在合并模型内）：丢弃旧修订与终态后的非终态事件
        if (event.eventRevision <= existing->second.event.eventRevision ||
            (IsTerminal(existing->second.event.state) && !IsTerminal(event.state))) {
            ++m_droppedEvents;
            return PublishAdmission::kCoalesced;
        }
        existing->second.event = event;
        ++m_coalescedEvents;
        m_eventCondition.notify_one();
        return PublishAdmission::kCoalesced;
    }
    if (!TryAdmitNoLock(IsTerminal(event.state), stoppingPhase)) {
        ++m_droppedEvents;
        return PublishAdmission::kRejected;
    }
    m_eventOrder.push_back(event.jobId);
    m_pendingByJob.emplace(event.jobId, PendingEvent{event, false});
    m_eventCondition.notify_one();
    return PublishAdmission::kAccepted;
}

void MasterSession::PrepareStop()
{
    bthread_t snapshotThread = 0;
    bool owner = false;
    {
        std::unique_lock<bthread::Mutex> lock(m_mutex);
        if (m_phase == SessionPhase::kRunning) {
            // 停机 owner：kRunning → kPreparingStop（本阶段不消耗 flush 预算）
            m_phase = SessionPhase::kPreparingStop;
            m_flushDone = false;
            owner = true;
            snapshotThread = m_snapshotThread;
            m_snapshotCondition.notify_all();
            m_eventCondition.notify_all();
        } else {
            // 并发调用者：等待 owner 完成快照 join（其他阶段为安全空操作）
            while (m_phase == SessionPhase::kPreparingStop && !m_snapshotJoined) {
                m_phaseCondition.wait(lock);
            }
            return;
        }
    }

    // 停止快照线程：此后不再发生快照上报与恢复注册
    if (owner && snapshotThread != 0) {
        bthread_join(snapshotThread, nullptr);
    }
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        m_snapshotJoined = true;
        m_phaseCondition.notify_all();
    }
}

void MasterSession::Stop()
{
    // 步骤 1：（若未调用）进入停机准备阶段
    PrepareStop();

    bthread_t eventThread = 0;
    bool registered = false;
    {
        std::unique_lock<bthread::Mutex> lock(m_mutex);
        if (m_phase == SessionPhase::kStopped) {
            return;
        }
        if (m_phase == SessionPhase::kDraining) {
            // 并发调用者：等待停机 owner 完成后返回
            while (m_phase != SessionPhase::kStopped) {
                m_phaseCondition.wait(lock);
            }
            return;
        }
        // 步骤 2：本调用者为停机 owner，标记生产者完成并起算 flush 预算
        // （调用方已停止 TaskService 并发布终态事件；预算不在 PrepareStop 消耗）
        m_phase = SessionPhase::kDraining;
        m_flushDeadline = std::chrono::steady_clock::now() + m_options.eventFlushDeadline;
        m_flushDone = false;
        eventThread = m_eventThread;
        registered = m_registered;
        m_registered = false;
        m_eventCondition.notify_all();
    }

    // 步骤 3：在刷新预算内等待事件队列排空
    if (eventThread != 0) {
        std::unique_lock<bthread::Mutex> lock(m_mutex);
        const auto hardDeadline = m_flushDeadline + std::chrono::milliseconds(m_options.rpcTimeoutMs);
        while (!m_flushDone && std::chrono::steady_clock::now() < hardDeadline) {
            m_flushCondition.wait_for(lock, kFlushPollInterval.count() * 1000);
        }
        if (!m_pendingByJob.empty()) {
            WARNLOG("MasterSession 停止时仍有 %zu 个任务事件未投递", m_pendingByJob.size());
            m_droppedEvents += m_pendingByJob.size();
            m_pendingByJob.clear();
            m_eventOrder.clear();
            m_retryCountByJob.clear();
        }
    }

    // 步骤 4：注销 Worker（快照线程已 join，不会再发生恢复注册）
    if (registered) {
        dcp::v1::UnregisterWorkerRequest request;
        request.set_endpoint(m_options.workerEndpoint);
        request.set_worker_instance_id(m_instanceId);
        dcp::v1::UnregisterWorkerResponse response;
        CallUnregisterWorker(request, &response);
        if (response.code() == 0) {
            INFOLOG("Worker 注销成功");
        } else {
            WARNLOG("Worker 注销失败：%s", response.message().c_str());
        }
    }

    // 步骤 5：停止事件线程并进入终态
    if (eventThread != 0) {
        bthread_join(eventThread, nullptr);
    }
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        m_phase = SessionPhase::kStopped;
        m_phaseCondition.notify_all();
    }
    INFOLOG("MasterSession 已停止");
}

bool MasterSession::IsTerminal(TaskExecutionState state)
{
    return state == TaskExecutionState::kSucceeded || state == TaskExecutionState::kFailed;
}

// ==================== RPC 适配 ====================

bool MasterSession::InitChannel()
{
    brpc::ChannelOptions options;
    options.protocol = kBrpcProtocol;
    options.timeout_ms = m_options.rpcTimeoutMs;
    options.connect_timeout_ms = kChannelConnectTimeoutMs;
    options.enable_circuit_breaker = true;
    options.max_retry = kChannelMaxRetry;
    options.hc_option.health_check_path = kMasterHealthCheckPath;
    options.hc_option.health_check_timeout_ms = kHealthCheckTimeoutMs;

    if (m_channel.Init(m_options.masterAddress.c_str(), &options) != 0) {
        return false;
    }
    m_stub = std::make_unique<dcp::v1::MasterWorkerControlService_Stub>(&m_channel);
    m_v2Stub = std::make_unique<dcp::master::v2::MasterControlService_Stub>(&m_channel);
    return true;
}

void MasterSession::CallRegisterWorkerV2(const dcp::master::v2::RegisterWorkerRequest& request,
                                         dcp::master::v2::RegisterWorkerResponse* response)
{
    if (!m_v2Stub) {
        response->set_success(false);
        response->set_message("MasterSession 未初始化");
        return;
    }
    brpc::Controller controller;
    controller.set_timeout_ms(m_options.rpcTimeoutMs);
    controller.set_max_retry(0);
    m_v2Stub->RegisterWorker(&controller, &request, response, nullptr);
    if (controller.Failed()) {
        response->set_success(false);
        response->set_message("Master v2 注册 RPC 失败：" + controller.ErrorText());
    }
}

void MasterSession::CallWorkerHeartbeat(const dcp::master::v2::WorkerHeartbeatRequest& request,
                                        dcp::master::v2::WorkerHeartbeatResponse* response)
{
    if (!m_v2Stub) {
        response->set_registered(false);
        return;
    }
    brpc::Controller controller;
    controller.set_timeout_ms(m_options.rpcTimeoutMs);
    controller.set_max_retry(0);
    m_v2Stub->WorkerHeartbeat(&controller, &request, response, nullptr);
    if (controller.Failed()) {
        response->set_registered(false);
    }
}

void MasterSession::CallReportPlugins(const dcp::master::v2::ReportPluginsRequest& request,
                                      dcp::master::v2::ReportPluginsResponse* response)
{
    if (!m_v2Stub) {
        response->set_success(false);
        response->set_message("MasterSession 未初始化");
        return;
    }
    brpc::Controller controller;
    controller.set_timeout_ms(m_options.rpcTimeoutMs);
    controller.set_max_retry(0);
    m_v2Stub->ReportPlugins(&controller, &request, response, nullptr);
    if (controller.Failed()) {
        response->set_success(false);
        response->set_message("Plugin 集合上报 RPC 失败：" + controller.ErrorText());
    }
}

void MasterSession::CallUnregisterWorker(const dcp::v1::UnregisterWorkerRequest& request,
                                         dcp::v1::UnregisterWorkerResponse* response)
{
    if (!m_stub) {
        response->set_code(kSchedulerUnavailableCode);
        response->set_message("MasterSession 未初始化");
        return;
    }
    brpc::Controller controller;
    controller.set_timeout_ms(m_options.rpcTimeoutMs);
    m_stub->UnregisterWorker(&controller, &request, response, nullptr);
    if (controller.Failed()) {
        response->set_code(kSchedulerUnavailableCode);
        response->set_message("Master 注销 RPC 失败：" + controller.ErrorText());
    }
}

void MasterSession::CallReportWorkerSnapshot(const dcp::v1::ReportWorkerSnapshotRequest& request,
                                             dcp::v1::ReportWorkerSnapshotResponse* response)
{
    if (!m_stub) {
        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_UNAVAILABLE);
        response->mutable_status()->set_message("MasterSession 未初始化");
        return;
    }
    brpc::Controller controller;
    controller.set_timeout_ms(m_options.rpcTimeoutMs);
    m_stub->ReportWorkerSnapshot(&controller, &request, response, nullptr);
    if (controller.Failed()) {
        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_UNAVAILABLE);
        response->mutable_status()->set_message("Worker 快照上报 RPC 失败：" + controller.ErrorText());
    }
}

void MasterSession::CallReportJobEvent(const dcp::v1::ReportJobEventRequest& request,
                                       dcp::v1::ReportJobEventResponse* response, std::chrono::milliseconds timeout)
{
    if (!m_stub) {
        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_UNAVAILABLE);
        response->mutable_status()->set_message("MasterSession 未初始化");
        return;
    }
    brpc::Controller controller;
    controller.set_timeout_ms(static_cast<int>(std::max(std::chrono::milliseconds(1), timeout).count()));
    m_stub->ReportJobEvent(&controller, &request, response, nullptr);
    if (controller.Failed()) {
        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_UNAVAILABLE);
        response->mutable_status()->set_message("Worker 任务事件上报 RPC 失败：" + controller.ErrorText());
    }
}

// ==================== 快照上报 ====================

void* MasterSession::SnapshotRoutine(void* argument)
{
    static_cast<MasterSession*>(argument)->RunSnapshotLoop();
    return nullptr;
}

void MasterSession::RunSnapshotLoop()
{
    const std::chrono::milliseconds maxBackoff = m_options.snapshotInterval * kSnapshotBackoffMultiplier;
    std::chrono::milliseconds waitDuration{0};  // 首轮立即捕获上报
    while (true) {
        if (waitDuration > std::chrono::milliseconds(0) && WaitSnapshotInterruptibly(waitDuration)) {
            return;
        }
        {
            std::lock_guard<bthread::Mutex> lock(m_mutex);
            m_snapshotNotify = false;
        }

        dcp::master::v2::WorkerHeartbeatRequest heartbeatRequest;
        heartbeatRequest.set_endpoint(m_options.workerEndpoint);
        heartbeatRequest.set_instance_id(m_instanceId);
        dcp::master::v2::WorkerHeartbeatResponse heartbeatResponse;
        CallWorkerHeartbeat(heartbeatRequest, &heartbeatResponse);
        if (!heartbeatResponse.registered() && !RecoverRegistration()) {
            {
                std::lock_guard<bthread::Mutex> lock(m_mutex);
                if (m_phase != SessionPhase::kRunning) {
                    return;
                }
            }
            WARNLOG("Worker v2 控制面会话恢复失败：endpoint=%s", m_options.workerEndpoint.c_str());
            waitDuration =
                std::min(waitDuration > std::chrono::milliseconds(0) ? waitDuration * 2 : m_options.snapshotInterval,
                         maxBackoff);
            continue;
        }

        if (!ReportPluginsIfDirty()) {
            waitDuration =
                std::min(waitDuration > std::chrono::milliseconds(0) ? waitDuration * 2 : m_options.snapshotInterval,
                         maxBackoff);
            continue;
        }

        const dcp::v1::ReportWorkerSnapshotRequest request = CaptureSnapshot();
        dcp::v1::ReportWorkerSnapshotResponse response;
        CallReportWorkerSnapshot(request, &response);

        const dcp::v1::OperationCode code = response.status().code();
        if (code == dcp::v1::OPERATION_CODE_OK) {
            UpdateMasterEpoch(response.master_epoch());
            waitDuration = m_options.snapshotInterval;
            continue;
        }
        if (code == dcp::v1::OPERATION_CODE_NOT_FOUND) {
            // 会话丢失：条件恢复注册并立即重放同一份快照
            if (RecoverRegistrationAndReplay(request, response)) {
                waitDuration = m_options.snapshotInterval;
                continue;
            }
            {
                std::lock_guard<bthread::Mutex> lock(m_mutex);
                if (m_phase != SessionPhase::kRunning) {
                    return;
                }
            }
            WARNLOG("Worker 快照会话恢复失败：revision=%llu", static_cast<unsigned long long>(request.revision()));
            waitDuration =
                std::min(waitDuration > std::chrono::milliseconds(0) ? waitDuration * 2 : m_options.snapshotInterval,
                         maxBackoff);
            continue;
        }
        if (code == dcp::v1::OPERATION_CODE_ALREADY_EXISTS || code == dcp::v1::OPERATION_CODE_INVALID_ARGUMENT) {
            PublishPermanentFailure(response.status().message());
            return;
        }
        WARNLOG("Worker 快照上报失败: revision=%llu message=%s", static_cast<unsigned long long>(request.revision()),
                response.status().message().c_str());
        waitDuration = std::min(
            waitDuration > std::chrono::milliseconds(0) ? waitDuration * 2 : m_options.snapshotInterval, maxBackoff);
    }
}

bool MasterSession::WaitSnapshotInterruptibly(std::chrono::milliseconds duration)
{
    std::unique_lock<bthread::Mutex> lock(m_mutex);
    while (m_phase == SessionPhase::kRunning && !m_snapshotNotify) {
        if (m_snapshotCondition.wait_for(lock, duration.count() * 1000) == ETIMEDOUT) {
            break;
        }
    }
    return m_phase != SessionPhase::kRunning;
}

dcp::master::v2::ReportPluginsRequest MasterSession::CapturePluginReport() const
{
    const worker::PluginProjection projection = m_plugins->CaptureProjection();
    std::map<PluginKey, std::string> namesByKey;
    for (const auto& instance : projection.plugins) {
        const PluginInfo& identity = instance.descriptor.identity;
        if (!IsValidPluginKey(identity.key) || identity.name.empty()) {
            continue;
        }
        namesByKey.emplace(identity.key, identity.name);
    }

    dcp::master::v2::ReportPluginsRequest request;
    request.set_endpoint(m_options.workerEndpoint);
    request.set_instance_id(m_instanceId);
    for (const auto& [key, name] : namesByKey) {
        auto* plugin = request.add_plugins();
        plugin->set_id(key.id);
        plugin->set_type(key.type == PluginType::kHost ? dcp::common::v2::Plugin::HOST
                                                       : dcp::common::v2::Plugin::MODEL);
        plugin->set_subtype(key.subtype);
        plugin->set_name(name);
    }
    return request;
}

bool MasterSession::ReportPluginsIfDirty()
{
    std::uint64_t generation = 0;
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        if (!m_pluginReportDirty) {
            return true;
        }
        generation = m_pluginReportGeneration;
    }

    const dcp::master::v2::ReportPluginsRequest request = CapturePluginReport();
    const std::string fingerprint = request.SerializeAsString();
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        if (fingerprint == m_lastPluginReportFingerprint) {
            if (generation == m_pluginReportGeneration) {
                m_pluginReportDirty = false;
            }
            return true;
        }
    }

    dcp::master::v2::ReportPluginsResponse response;
    CallReportPlugins(request, &response);
    if (!response.success()) {
        WARNLOG("Plugin 完整集合上报失败：%s", response.message().c_str());
        return false;
    }

    std::lock_guard<bthread::Mutex> lock(m_mutex);
    m_lastPluginReportFingerprint = fingerprint;
    if (generation == m_pluginReportGeneration) {
        m_pluginReportDirty = false;
    }
    return true;
}

bool MasterSession::RecoverRegistration()
{
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        if (m_phase != SessionPhase::kRunning) {
            return false;
        }
    }

    dcp::master::v2::RegisterWorkerRequest request;
    request.set_endpoint(m_options.workerEndpoint);
    request.set_instance_id(m_instanceId);
    request.set_capacity(static_cast<std::uint32_t>(m_options.maxConcurrency));
    dcp::master::v2::RegisterWorkerResponse response;
    CallRegisterWorkerV2(request, &response);
    if (!response.success()) {
        return false;
    }

    std::lock_guard<bthread::Mutex> lock(m_mutex);
    if (m_phase != SessionPhase::kRunning) {
        return false;
    }
    m_pluginReportDirty = true;
    ++m_pluginReportGeneration;
    m_lastPluginReportFingerprint.clear();
    return true;
}

dcp::v1::ReportWorkerSnapshotRequest MasterSession::CaptureSnapshot()
{
    // 在锁外捕获投影，避免持锁执行目录遍历
    worker::PluginProjection projection = m_plugins->CaptureProjection();
    const LoadSnapshot loadSnapshot = m_tasks->CaptureLoadSnapshot();

    dcp::v1::ReportWorkerSnapshotRequest request;
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        request.set_endpoint(m_options.workerEndpoint);
        request.set_worker_instance_id(m_instanceId);
    }
    request.set_active_tasks(static_cast<std::uint32_t>(loadSnapshot.activeTasks));
    request.set_max_tasks(static_cast<std::uint32_t>(loadSnapshot.maxTasks));

    for (const auto& instance : projection.plugins) {
        dcp::v1::PluginInstanceSnapshot snapshot;
        snapshot.set_instance_id(instance.instanceId);
        snapshot.set_rpc_endpoint(instance.rpcEndpoint);
        snapshot.set_process_id(instance.processId);
        snapshot.mutable_plugin_descriptor()->set_plugin_id(instance.descriptor.identity.key.id);
        snapshot.mutable_plugin_descriptor()->set_contract_digest(instance.descriptor.contractDigest);
        if (instance.descriptor.identity.key.type == worker::PluginKind::kHost) {
            snapshot.mutable_plugin_descriptor()->set_type(dcp::v1::PLUGIN_TYPE_HOST);
            for (const auto& capability : instance.descriptor.capabilities) {
                snapshot.mutable_plugin_descriptor()->mutable_host()->add_capabilities(capability);
            }
        } else {
            snapshot.mutable_plugin_descriptor()->set_type(dcp::v1::PLUGIN_TYPE_MODEL);
            if (!instance.descriptor.capabilities.empty()) {
                snapshot.mutable_plugin_descriptor()->mutable_model()->set_algorithm(
                    instance.descriptor.capabilities.front());
            }
            if (!instance.descriptor.modelInfoJson.empty()) {
                snapshot.mutable_plugin_descriptor()->mutable_model()->set_model_info_json(
                    instance.descriptor.modelInfoJson);
            }
        }
        request.add_plugins()->CopyFrom(snapshot);
    }

    // 内容指纹（revision 归零）变化时递增 revision，保证可重放且幂等
    const std::string fingerprint = request.SerializeAsString();
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    if (fingerprint != m_lastSnapshotFingerprint) {
        m_lastSnapshotFingerprint = fingerprint;
        ++m_revision;
    }
    request.set_revision(m_revision);
    return request;
}

bool MasterSession::RecoverRegistrationAndReplay(const dcp::v1::ReportWorkerSnapshotRequest& request,
                                                 const dcp::v1::ReportWorkerSnapshotResponse& response)
{
    if (!RecoverRegistration()) {
        return false;
    }
    UpdateMasterEpoch(response.master_epoch());

    // 恢复注册成功后立即重放同一份完整快照
    dcp::v1::ReportWorkerSnapshotResponse replayResponse;
    CallReportWorkerSnapshot(request, &replayResponse);
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        if (m_phase != SessionPhase::kRunning) {
            return false;
        }
    }
    const dcp::v1::OperationCode replayCode = replayResponse.status().code();
    if (replayCode == dcp::v1::OPERATION_CODE_OK) {
        UpdateMasterEpoch(replayResponse.master_epoch());
        INFOLOG("Worker 快照会话已恢复：endpoint=%s", m_options.workerEndpoint.c_str());
        return true;
    }
    if (replayCode == dcp::v1::OPERATION_CODE_ALREADY_EXISTS ||
        replayCode == dcp::v1::OPERATION_CODE_INVALID_ARGUMENT) {
        PublishPermanentFailure(replayResponse.status().message());
    }
    return false;
}

void MasterSession::NotifySnapshot()
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    if (m_phase != SessionPhase::kRunning) {
        return;
    }
    m_snapshotNotify = true;
    m_snapshotCondition.notify_one();
}

void MasterSession::NotifyPluginsChanged()
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    if (m_phase != SessionPhase::kRunning) {
        return;
    }
    m_pluginReportDirty = true;
    ++m_pluginReportGeneration;
    m_snapshotNotify = true;
    m_snapshotCondition.notify_one();
}

void MasterSession::UpdateMasterEpoch(const std::string& masterEpoch)
{
    if (masterEpoch.empty()) {
        return;
    }
    std::string previousEpoch;
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        previousEpoch = m_masterEpoch;
        m_masterEpoch = masterEpoch;
    }
    if (previousEpoch != masterEpoch) {
        INFOLOG("Master epoch 已更新: old=%s new=%s", previousEpoch.c_str(), masterEpoch.c_str());
    }
}

void MasterSession::PublishPermanentFailure(const std::string& message)
{
    if (m_options.permanentFailureCallback) {
        // 回调为构造期固定的上层通知 seam：异常隔离，绝不终止快照线程
        try {
            m_options.permanentFailureCallback(message);
        } catch (const std::exception& error) {
            ERRLOG("Worker 快照永久拒绝回调抛出异常: %s", error.what());
        } catch (...) {
            ERRLOG("Worker 快照永久拒绝回调抛出未知异常");
        }
        return;
    }
    ERRLOG("Worker 快照被永久拒绝: endpoint=%s message=%s", m_options.workerEndpoint.c_str(), message.c_str());
    brpc::AskToQuit();
}

// ==================== 事件投递 ====================

void* MasterSession::EventRoutine(void* argument)
{
    static_cast<MasterSession*>(argument)->RunEventLoop();
    return nullptr;
}

void MasterSession::RunEventLoop()
{
    while (true) {
        WorkerTaskEvent event;
        std::chrono::milliseconds sendTimeout{m_options.rpcTimeoutMs};
        {
            std::unique_lock<bthread::Mutex> lock(m_mutex);
            // 空队列时等待；仅在 kDraining（生产者已完成）才允许退出或按预算收尾，
            // kPreparingStop 阶段严禁因超时退出（停机终态尚未到齐）
            while (m_eventOrder.empty() && m_phase != SessionPhase::kDraining) {
                m_eventCondition.wait(lock);
            }
            if (m_eventOrder.empty()) {
                // 生产者已完成且队列排空：刷新结束
                m_flushDone = true;
                m_flushCondition.notify_all();
                return;
            }
            if (m_phase == SessionPhase::kDraining) {
                // 停机刷新：超出预算即构成确定失败条件
                if (std::chrono::steady_clock::now() >= m_flushDeadline) {
                    m_flushDone = true;
                    m_flushCondition.notify_all();
                    return;
                }
                const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
                    m_flushDeadline - std::chrono::steady_clock::now());
                sendTimeout = std::min(sendTimeout, std::max(remaining, std::chrono::milliseconds(1)));
            }
            // 队首事件标记在途（保留在容量与合并模型内），锁外执行 RPC
            const std::string& jobId = m_eventOrder.front();
            const auto pending = m_pendingByJob.find(jobId);
            if (pending == m_pendingByJob.end()) {
                m_eventOrder.pop_front();  // 防御：顺序节点与表项不一致
                continue;
            }
            pending->second.inFlight = true;
            event = pending->second.event;
        }

        dcp::v1::ReportJobEventResponse response;
        CallReportJobEvent(BuildEventRequest(event), &response, sendTimeout);
        const dcp::v1::OperationCode code = response.status().code();

        std::unique_lock<bthread::Mutex> lock(m_mutex);
        auto pending = m_pendingByJob.find(event.jobId);
        if (pending != m_pendingByJob.end() && pending->second.event.eventRevision > event.eventRevision) {
            // 在途期间已合并更高修订：旧 RPC 响应只属于发送时的修订，
            // 不得成功删除或失败消耗新修订的重试预算；保留队首并立即发送最新修订。
            pending->second.inFlight = false;
            m_retryCountByJob.erase(event.jobId);
            continue;
        }
        if (code == dcp::v1::OPERATION_CODE_OK || code == dcp::v1::OPERATION_CODE_NOT_SUPPORTED) {
            if (pending != m_pendingByJob.end()) {
                RemoveFromQueueNoLock(event.jobId);
                m_retryCountByJob.erase(event.jobId);
            } else {
                if (!m_eventOrder.empty() && m_eventOrder.front() == event.jobId) {
                    m_eventOrder.pop_front();
                }
                m_retryCountByJob.erase(event.jobId);
            }
            continue;
        }

        // 失败：在途标记清除，事件保留在队首（无需重新准入，容量模型不变）
        if (pending != m_pendingByJob.end()) {
            pending->second.inFlight = false;
        }
        const bool draining = m_phase == SessionPhase::kDraining;
        const bool transientFailure = code == dcp::v1::OPERATION_CODE_UNAVAILABLE;
        const std::uint32_t retryCount = ++m_retryCountByJob[event.jobId];
        const bool retriesExhausted = retryCount > m_options.maxEventRetries;
        const bool deadlineReached = draining && std::chrono::steady_clock::now() >= m_flushDeadline;
        // 确定失败条件：刷新期的非临时业务失败、重试耗尽、刷新预算耗尽
        if ((draining && !transientFailure) || retriesExhausted || deadlineReached) {
            WARNLOG("Worker 任务事件确定失败，丢弃：job=%s retries=%u code=%d draining=%d", event.jobId.c_str(),
                    retryCount, static_cast<int>(code), static_cast<int>(draining));
            ++m_droppedEvents;
            m_retryCountByJob.erase(event.jobId);
            RemoveFromQueueNoLock(event.jobId);
            if (m_phase == SessionPhase::kDraining && (m_eventOrder.empty() || deadlineReached)) {
                m_flushDone = true;
                m_flushCondition.notify_all();
                return;
            }
            continue;
        }
        // 临时失败：等待重试，刷新期等待不超出剩余预算
        std::chrono::milliseconds waitBudget = m_options.eventRetryInterval;
        if (draining) {
            const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
                m_flushDeadline - std::chrono::steady_clock::now());
            waitBudget = std::max(std::min(waitBudget, remaining), std::chrono::milliseconds(1));
        }
        m_eventCondition.wait_for(lock, waitBudget.count() * 1000);
    }
}

bool MasterSession::TryAdmitNoLock(bool incomingTerminal, bool stoppingPhase)
{
    // 运行期准入上限 = 硬上限 - 停机保留区；停机阶段终态可使用保留区（在途事件计入）
    const std::size_t admissionLimit =
        stoppingPhase ? m_options.eventQueueCapacity : m_options.eventQueueCapacity - m_options.terminalEventReserve;
    if (m_pendingByJob.size() < admissionLimit) {
        return true;
    }
    if (!incomingTerminal) {
        return false;
    }
    // 终态事件优先：驱逐最旧的非终态事件（在途事件不可驱逐）
    for (auto order = m_eventOrder.begin(); order != m_eventOrder.end(); ++order) {
        const auto pending = m_pendingByJob.find(*order);
        if (pending != m_pendingByJob.end() && !pending->second.inFlight && !IsTerminal(pending->second.event.state)) {
            m_retryCountByJob.erase(pending->first);
            m_pendingByJob.erase(pending);
            m_eventOrder.erase(order);
            ++m_droppedEvents;
            return true;
        }
    }
    // 队列已达准入上限且全为终态/在途：拒绝（停机阶段在保留区 ≥ maxTasks 时不可达）
    return false;
}

void MasterSession::RemoveFromQueueNoLock(const std::string& jobId)
{
    m_pendingByJob.erase(jobId);
    const auto order = std::find(m_eventOrder.begin(), m_eventOrder.end(), jobId);
    if (order != m_eventOrder.end()) {
        m_eventOrder.erase(order);
    }
}

dcp::v1::ReportJobEventRequest MasterSession::BuildEventRequest(const WorkerTaskEvent& event) const
{
    dcp::v1::ReportJobEventRequest request;
    request.set_endpoint(m_options.workerEndpoint);
    request.set_worker_instance_id(m_instanceId);
    request.set_job_id(event.jobId);
    request.set_event_revision(event.eventRevision);
    request.set_state(MapToProtoJobState(event.state));
    request.set_progress_percent(event.progressPercent);
    ParseJsonToStruct(event.result, request.mutable_result());
    request.set_error_message(event.errorMessage);
    return request;
}

}  // namespace dcp
