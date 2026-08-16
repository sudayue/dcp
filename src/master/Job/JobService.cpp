/**
 * @file JobService.cpp
 * @brief Master Job 生命周期编排实现
 */

#include "JobService.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <utility>

#include <nlohmann/json.hpp>

#include "Identity/Uuid.h"
#include "Log/Log.h"
#include "Protocol/ProtocolValidation.h"

namespace dcp {
namespace {

constexpr auto kMaximumSweepInterval = std::chrono::milliseconds(std::numeric_limits<std::int64_t>::max() / 1000);
constexpr std::size_t kMaximumJobIdGenerationAttempts = 3;

}  // namespace

JobService::JobService(JobRegistry& jobRegistry, WorkerService& workerService, JobExecutionPort executionPort,
                       JobServiceOptions options, JobIdGenerator jobIdGenerator)
    : m_jobRegistry(jobRegistry),
      m_workerService(workerService),
      m_executionPort(std::move(executionPort)),
      m_options(options),
      m_jobIdGenerator(jobIdGenerator ? std::move(jobIdGenerator) : JobIdGenerator([]() { return GenerateUuidV4(); }))
{
    if (!m_executionPort.startTask || !m_executionPort.calculate || !m_executionPort.getTask) {
        throw std::invalid_argument("JobExecutionPort 的 startTask/calculate/getTask 回调不得为空");
    }
    if (m_options.maxReconcileSlots == 0) {
        throw std::invalid_argument("maxReconcileSlots 必须大于 0");
    }
    if (m_options.reconcileInitialBackoff.count() <= 0 || m_options.reconcileMaxBackoff.count() <= 0) {
        throw std::invalid_argument("对账退避时间必须大于 0");
    }
    if (m_options.reconcileBackoffMultiplier < 1) {
        throw std::invalid_argument("reconcileBackoffMultiplier 必须 >= 1");
    }
    if (m_options.reconcileMaxBackoff < m_options.reconcileInitialBackoff) {
        throw std::invalid_argument("reconcileMaxBackoff 不得小于 reconcileInitialBackoff");
    }
    m_options.sweepInterval = std::clamp(m_options.sweepInterval, std::chrono::milliseconds(1), kMaximumSweepInterval);
    m_options.refreshStaleThreshold = std::max(std::chrono::milliseconds(0), m_options.refreshStaleThreshold);
}

JobService::JobService(JobRegistry& jobRegistry, WorkerService& workerService, JobExecutionPort executionPort,
                       std::chrono::milliseconds sweepInterval, std::chrono::milliseconds refreshStaleThreshold,
                       JobIdGenerator jobIdGenerator)
    : JobService(jobRegistry, workerService, std::move(executionPort),
                 JobServiceOptions{sweepInterval, refreshStaleThreshold}, std::move(jobIdGenerator))
{
}

JobService::~JobService()
{
    Stop();
}

RouteJobStartResult JobService::StartJob(const std::string& routeKey, const std::string& payloadJson)
{
    // D5.1-1: 校验输入
    const nlohmann::json payload = nlohmann::json::parse(payloadJson, nullptr, false);
    if (!IsValidRouteKey(routeKey) || payload.is_discarded() || !payload.is_object()) {
        return {JobEventCode::kInvalidArgument, "route_key 或 JSON payload 无效", ""};
    }
    {
        std::lock_guard<bthread::Mutex> lock(m_reconcileMutex);
        if (!m_accepting) {
            return {JobEventCode::kUnavailable, "服务尚未启动或正在停止，不接受新任务", ""};
        }
    }

    // D5.1-2: 选择 Worker
    const WorkerRouteSelectionResult selection = m_workerService.SelectWorker(routeKey);
    if (!selection.target.has_value()) {
        const bool routeNotFound = selection.status == WorkerRouteSelectionStatus::kNotFound;
        const JobEventCode errorCode = routeNotFound ? JobEventCode::kNotFound : JobEventCode::kUnavailable;
        const std::string errorMessage =
            routeNotFound ? "route_key 没有可用 Worker" : "支持 route_key 的 Worker 均已满载";
        std::optional<std::string> jobId;
        {
            std::lock_guard<bthread::Mutex> lock(m_reconcileMutex);
            if (!m_accepting) {
                return {JobEventCode::kUnavailable, "服务正在停止，不接受新任务", ""};
            }
            jobId = CreateFailedJob(routeKey, errorMessage);
        }
        if (!jobId.has_value()) {
            return {JobEventCode::kInternalError, "无法创建 Job 记录", ""};
        }
        return {errorCode, errorMessage, *jobId};
    }

    // D5.1-3/4/5: 生成 jobId，原子预留对账项并创建绑定 Job；碰撞时只回滚本次预留。
    std::string jobId;
    bool jobCreated = false;
    for (std::size_t attempt = 0; attempt < kMaximumJobIdGenerationAttempts; ++attempt) {
        jobId = m_jobIdGenerator();
        ReconcileItem item;
        item.jobId = jobId;
        item.target = *selection.target;
        item.command = StartTaskCommand{jobId, routeKey, payloadJson};
        item.phase = ReconcilePhase::kFirstCallInFlight;
        item.nextAttemptAt = std::chrono::steady_clock::now() + ComputeBackoff(0);

        {
            std::lock_guard<bthread::Mutex> lock(m_reconcileMutex);
            if (!m_accepting) {
                return {JobEventCode::kUnavailable, "服务正在停止，不接受新任务", ""};
            }
            if (m_reconcileItems.size() >= m_options.maxReconcileSlots) {
                return {JobEventCode::kUnavailable, "对账队列已满，请稍后重试", ""};
            }
            if (!m_reconcileItems.emplace(jobId, std::move(item)).second) {
                continue;
            }
        }

        JobRecord record;
        record.jobId = jobId;
        record.routeKey = routeKey;
        record.workerEndpoint = selection.target->endpoint;
        record.workerInstanceId = selection.target->workerInstanceId;
        record.updatedAt = std::chrono::steady_clock::now();
        if (m_jobRegistry.CreatePendingJob(record)) {
            jobCreated = true;
            break;
        }
        RemoveReconcileItem(jobId);
    }
    if (!jobCreated) {
        return {JobEventCode::kInternalError, "无法创建 Job 记录", ""};
    }

    // D5.1-6: 不持锁调用 port.startTask
    const StartTaskResult dispatchResult =
        CallStartNoThrow(*selection.target, StartTaskCommand{jobId, routeKey, payloadJson}, "首次分发");

    // D5.1-7: 应用结果
    HandleStartResult(jobId, *selection.target, dispatchResult);

    if (dispatchResult.status == WorkerCallStatus::kOk) {
        return {JobEventCode::kOk, "任务已接受", jobId};
    }
    if (dispatchResult.status == WorkerCallStatus::kIndeterminate) {
        return {JobEventCode::kUnavailable, "接收结果待确认", jobId};
    }
    const JobEventCode mappedCode =
        dispatchResult.status == WorkerCallStatus::kNotFound          ? JobEventCode::kNotFound
        : dispatchResult.status == WorkerCallStatus::kInvalidArgument ? JobEventCode::kInvalidArgument
        : dispatchResult.status == WorkerCallStatus::kAlreadyExists   ? JobEventCode::kInvalidArgument
        : (dispatchResult.status == WorkerCallStatus::kUnavailable ||
           dispatchResult.status == WorkerCallStatus::kCapacityExhausted ||
           dispatchResult.status == WorkerCallStatus::kRejected ||
           dispatchResult.status == WorkerCallStatus::kInstanceMismatch ||
           dispatchResult.status == WorkerCallStatus::kTransportFailure)
            ? JobEventCode::kUnavailable
            : JobEventCode::kInternalError;
    return {mappedCode, dispatchResult.message, jobId};
}

CalculateResult JobService::Calculate(const std::string& routeKey, const std::string& payloadJson)
{
    return Run(routeKey, payloadJson);
}

CalculateResult JobService::Run(const std::string& routeKey, const std::string& payloadJson)
{
    const nlohmann::json payload = nlohmann::json::parse(payloadJson, nullptr, false);
    if (!IsValidRouteKey(routeKey) || payload.is_discarded() || !payload.is_object()) {
        return {WorkerCallStatus::kInvalidArgument, "", "route_key 或 JSON payload 无效"};
    }

    WorkerReservationResult reservationResult = m_workerService.ReserveWorker(routeKey);
    if (!reservationResult.reservation.has_value()) {
        const WorkerCallStatus status = reservationResult.status == WorkerRouteSelectionStatus::kNotFound
                                            ? WorkerCallStatus::kNotFound
                                            : WorkerCallStatus::kUnavailable;
        const std::string message = reservationResult.status == WorkerRouteSelectionStatus::kNotFound
                                        ? "route_key 没有可用 Worker"
                                        : "支持 route_key 的 Worker 均已满载";
        return {status, "", message};
    }

    const WorkerDispatchTarget target = reservationResult.reservation->Target();
    CalculateResult result = CallCalculateNoThrow(target, CalculateCommand{routeKey, payloadJson});
    if (result.status == WorkerCallStatus::kTransportFailure) {
        m_workerService.InvalidateSession(target, "Worker v2 Calculate 传输失败");
    }
    return result;
}

void JobService::HandleStartResult(const std::string& jobId, const WorkerDispatchTarget& target,
                                   const StartTaskResult& result)
{
    if (result.status == WorkerCallStatus::kOk) {
        m_jobRegistry.ApplyDispatchAccepted(jobId, target);
        RemoveReconcileItem(jobId);
        return;
    }

    if (result.status == WorkerCallStatus::kIndeterminate) {
        // Job 保持 kPending，对账项转 kWaiting
        std::lock_guard<bthread::Mutex> lock(m_reconcileMutex);
        auto iter = m_reconcileItems.find(jobId);
        if (iter != m_reconcileItems.end()) {
            iter->second.phase = ReconcilePhase::kWaiting;
        }
        m_reconcileCondition.notify_all();
        return;
    }

    // 确定拒绝或传输失败（RPC 前）
    InvalidateOnInstanceMismatch(result.status, target);
    if (result.status == WorkerCallStatus::kInstanceMismatch) {
        RemoveReconcileItemsForTarget(target);
    } else {
        m_jobRegistry.ApplyDispatchFailureIfPending(jobId, result.message);
        RemoveReconcileItem(jobId);
    }
}

void JobService::RemoveReconcileItem(const std::string& jobId)
{
    std::lock_guard<bthread::Mutex> lock(m_reconcileMutex);
    m_reconcileItems.erase(jobId);
}

void JobService::RemoveReconcileItemsForTarget(const WorkerDispatchTarget& target)
{
    std::lock_guard<bthread::Mutex> lock(m_reconcileMutex);
    for (auto iter = m_reconcileItems.begin(); iter != m_reconcileItems.end();) {
        if (iter->second.target.endpoint == target.endpoint &&
            iter->second.target.workerInstanceId == target.workerInstanceId) {
            iter = m_reconcileItems.erase(iter);
        } else {
            ++iter;
        }
    }
}

std::chrono::milliseconds JobService::ComputeBackoff(std::uint32_t attempts) const
{
    std::int64_t backoffMs = m_options.reconcileInitialBackoff.count();
    const std::int64_t maxBackoffMs = m_options.reconcileMaxBackoff.count();
    const std::int64_t multiplier = m_options.reconcileBackoffMultiplier;
    for (std::uint32_t i = 0; i < attempts && backoffMs < m_options.reconcileMaxBackoff.count(); ++i) {
        if (backoffMs > maxBackoffMs / multiplier) {
            backoffMs = maxBackoffMs;
            break;
        }
        backoffMs *= multiplier;
    }
    return std::chrono::milliseconds(std::min(backoffMs, maxBackoffMs));
}

std::optional<std::string> JobService::CreateFailedJob(const std::string& routeKey, const std::string& errorMessage)
{
    for (std::size_t attempt = 0; attempt < kMaximumJobIdGenerationAttempts; ++attempt) {
        const std::string jobId = m_jobIdGenerator();
        if (m_jobRegistry.CreateFailedJob(jobId, routeKey, errorMessage)) {
            return jobId;
        }
    }
    return std::nullopt;
}

StartTaskResult JobService::CallStartNoThrow(const WorkerDispatchTarget& target, const StartTaskCommand& command,
                                             std::string_view operation) const
{
    try {
        return m_executionPort.startTask(target, command);
    } catch (const std::exception& error) {
        const std::string message =
            std::string(operation) + "调用 Worker StartTask 异常，接收结果未知: " + error.what();
        WARNLOG("%s", message.c_str());
        return {WorkerCallStatus::kIndeterminate, message};
    } catch (...) {
        const std::string message = std::string(operation) + "调用 Worker StartTask 发生未知异常，接收结果未知";
        WARNLOG("%s", message.c_str());
        return {WorkerCallStatus::kIndeterminate, message};
    }
}

CalculateResult JobService::CallCalculateNoThrow(const WorkerDispatchTarget& target,
                                                 const CalculateCommand& command) const
{
    try {
        return m_executionPort.calculate(target, command);
    } catch (const std::exception& error) {
        const std::string message = std::string("调用 Worker Calculate 异常: ") + error.what();
        WARNLOG("%s", message.c_str());
        return {WorkerCallStatus::kInternal, "", message};
    } catch (...) {
        const std::string message = "调用 Worker Calculate 发生未知异常";
        WARNLOG("%s", message.c_str());
        return {WorkerCallStatus::kInternal, "", message};
    }
}

QueryTaskResult JobService::CallGetNoThrow(const WorkerDispatchTarget& target, const QueryTaskCommand& command) const
{
    try {
        return m_executionPort.getTask(target, command);
    } catch (const std::exception& error) {
        QueryTaskResult result;
        result.status = WorkerCallStatus::kInternal;
        result.message = std::string("调用 Worker GetTask 异常: ") + error.what();
        WARNLOG("%s", result.message.c_str());
        return result;
    } catch (...) {
        QueryTaskResult result;
        result.status = WorkerCallStatus::kInternal;
        result.message = "调用 Worker GetTask 发生未知异常";
        WARNLOG("%s", result.message.c_str());
        return result;
    }
}

std::optional<MasterJobRecord> JobService::GetJob(const std::string& jobId)
{
    const auto current = m_jobRegistry.FindJob(jobId);
    if (!current.has_value() || IsTerminal(current->state) || current->workerEndpoint.empty() ||
        (std::chrono::steady_clock::now() - current->updatedAt) < m_options.refreshStaleThreshold) {
        return current;
    }

    const WorkerDispatchTarget target{current->workerEndpoint, current->workerInstanceId};
    if (!m_workerService.IsWorkerAvailable(target.endpoint, target.workerInstanceId)) {
        m_jobRegistry.FailJobsForWorker(target.endpoint, target.workerInstanceId, "绑定 Worker 已失效或快照过期");
        return m_jobRegistry.FindJob(jobId);
    }

    const QueryTaskResult refreshResult = CallGetNoThrow(target, QueryTaskCommand{jobId});

    // D6: 仅 kInstanceMismatch 触发会话失效（InvalidateSession 内部连带 FailJobsForWorker）
    if (refreshResult.status == WorkerCallStatus::kInstanceMismatch) {
        m_workerService.InvalidateSession(target, "Worker 实例已变更");
        return m_jobRegistry.FindJob(jobId);
    }

    // D6: 有效快照证明 Worker 已接受，应用刷新并收敛对账
    if (refreshResult.fetched) {
        JobRefreshData refreshData;
        refreshData.fetched = true;
        refreshData.state = refreshResult.state;
        refreshData.progressPercent = refreshResult.progressPercent;
        refreshData.resultJson = refreshResult.resultJson;
        refreshData.errorMessage = refreshResult.errorMessage;
        if (m_jobRegistry.ApplyWorkerRefresh(jobId, target, refreshData)) {
            RemoveReconcileItem(jobId);
        }
        return m_jobRegistry.FindJob(jobId);
    }

    // D6: kTransportFailure/kUnavailable/kNotFound/kInternal/kRejected — 保留缓存，不触碰 Worker
    return m_jobRegistry.FindJob(jobId);
}

std::size_t JobService::JobCount() const
{
    return m_jobRegistry.JobCount();
}

JobEventApplyResult JobService::ApplyEvent(const WorkerJobEvent& event)
{
    const WorkerDispatchTarget target{event.endpoint, event.workerInstanceId};
    const JobEventApplyResult result = m_jobRegistry.ApplyWorkerEvent(
        event, m_workerService.IsWorkerAvailable(target.endpoint, target.workerInstanceId));
    if (result.code == JobEventCode::kOk) {
        RemoveReconcileItem(event.jobId);
    }
    return result;
}

void JobService::FailJobsForWorker(const std::string& endpoint, const std::string& workerInstanceId,
                                   const std::string& errorMessage)
{
    m_jobRegistry.FailJobsForWorker(endpoint, workerInstanceId, errorMessage);
    const WorkerDispatchTarget target{endpoint, workerInstanceId};
    RemoveReconcileItemsForTarget(target);
}

void JobService::SweepJobs()
{
    m_jobRegistry.CleanupTerminalJobs();
}

bool JobService::Start()
{
    {
        std::unique_lock<bthread::Mutex> lifecycleLock(m_lifecycleMutex);
        while (m_lifecycleState == LifecycleState::kStarting || m_lifecycleState == LifecycleState::kStopping) {
            m_lifecycleCondition.wait(lifecycleLock);
        }
        if (m_lifecycleState == LifecycleState::kRunning) {
            return true;
        }
        m_lifecycleState = LifecycleState::kStarting;
    }
    {
        std::lock_guard<bthread::Mutex> reconcileLock(m_reconcileMutex);
        m_running.store(true, std::memory_order_release);
        m_accepting = false;
    }

    if (bthread_start_background(&m_sweepBthread, nullptr, &JobService::SweepRoutine, this) != 0) {
        m_running.store(false, std::memory_order_release);
        std::lock_guard<bthread::Mutex> lifecycleLock(m_lifecycleMutex);
        m_lifecycleState = LifecycleState::kStopped;
        m_lifecycleCondition.notify_all();
        return false;
    }
    if (bthread_start_background(&m_reconcileBthread, nullptr, &JobService::ReconcileRoutine, this) != 0) {
        m_running.store(false, std::memory_order_release);
        m_waitCondition.notify_all();
        bthread_join(m_sweepBthread, nullptr);
        std::lock_guard<bthread::Mutex> lifecycleLock(m_lifecycleMutex);
        m_lifecycleState = LifecycleState::kStopped;
        m_lifecycleCondition.notify_all();
        return false;
    }
    {
        std::lock_guard<bthread::Mutex> reconcileLock(m_reconcileMutex);
        m_accepting = true;
    }
    {
        std::lock_guard<bthread::Mutex> lifecycleLock(m_lifecycleMutex);
        m_lifecycleState = LifecycleState::kRunning;
        m_lifecycleCondition.notify_all();
    }
    return true;
}

void JobService::Stop()
{
    {
        std::unique_lock<bthread::Mutex> lifecycleLock(m_lifecycleMutex);
        while (m_lifecycleState == LifecycleState::kStarting || m_lifecycleState == LifecycleState::kStopping) {
            m_lifecycleCondition.wait(lifecycleLock);
        }
        if (m_lifecycleState == LifecycleState::kStopped) {
            std::lock_guard<bthread::Mutex> reconcileLock(m_reconcileMutex);
            m_accepting = false;
            m_running.store(false, std::memory_order_release);
            return;
        }
        m_lifecycleState = LifecycleState::kStopping;
    }
    {
        std::lock_guard<bthread::Mutex> reconcileLock(m_reconcileMutex);
        m_accepting = false;
        m_running.store(false, std::memory_order_release);
    }
    m_waitCondition.notify_all();
    m_reconcileCondition.notify_all();
    bthread_join(m_sweepBthread, nullptr);
    bthread_join(m_reconcileBthread, nullptr);
    {
        std::lock_guard<bthread::Mutex> lifecycleLock(m_lifecycleMutex);
        m_lifecycleState = LifecycleState::kStopped;
        m_lifecycleCondition.notify_all();
    }
}

std::size_t JobService::ReconcileItemCount() const
{
    std::lock_guard<bthread::Mutex> lock(m_reconcileMutex);
    return m_reconcileItems.size();
}

void JobService::InvalidateOnInstanceMismatch(WorkerCallStatus status, const WorkerDispatchTarget& target)
{
    if (status == WorkerCallStatus::kInstanceMismatch) {
        m_workerService.InvalidateSession(target, "Worker 实例已变更");
    }
}

bool JobService::IsTerminal(JobState state)
{
    return state == JobState::kSucceeded || state == JobState::kFailed;
}

void* JobService::SweepRoutine(void* argument)
{
    auto* service = static_cast<JobService*>(argument);
    while (service->m_running.load(std::memory_order_acquire)) {
        service->SweepJobs();
        std::unique_lock<bthread::Mutex> waitLock(service->m_waitMutex);
        if (!service->m_running.load(std::memory_order_acquire)) {
            break;
        }
        service->m_waitCondition.wait_for(waitLock,
                                          static_cast<int64_t>(service->m_options.sweepInterval.count()) * 1000);
    }
    return nullptr;
}

void* JobService::ReconcileRoutine(void* argument)
{
    auto* service = static_cast<JobService*>(argument);
    while (service->m_running.load(std::memory_order_acquire)) {
        // D5.3-1/2: 锁内等待到期项
        std::string jobId;
        WorkerDispatchTarget target;
        StartTaskCommand command;
        {
            std::unique_lock<bthread::Mutex> lock(service->m_reconcileMutex);
            while (true) {
                if (!service->m_running.load(std::memory_order_acquire)) {
                    return nullptr;
                }
                // 找最早到期的 kWaiting 项
                auto now = std::chrono::steady_clock::now();
                std::string bestId;
                auto bestTime = std::chrono::steady_clock::time_point::max();
                for (auto& [id, item] : service->m_reconcileItems) {
                    if (item.phase == ReconcilePhase::kWaiting && item.nextAttemptAt <= now &&
                        item.nextAttemptAt < bestTime) {
                        bestId = id;
                        bestTime = item.nextAttemptAt;
                    }
                }
                if (!bestId.empty()) {
                    auto& item = service->m_reconcileItems[bestId];
                    item.phase = ReconcilePhase::kReconcileCallInFlight;
                    jobId = item.jobId;
                    target = item.target;
                    command = item.command;
                    break;
                }
                // 计算最近到期时间用于等待
                auto nextWakeup = std::chrono::steady_clock::time_point::max();
                bool hasWaiting = false;
                for (const auto& [id, item] : service->m_reconcileItems) {
                    if (item.phase == ReconcilePhase::kWaiting) {
                        hasWaiting = true;
                        if (item.nextAttemptAt < nextWakeup) {
                            nextWakeup = item.nextAttemptAt;
                        }
                    }
                }
                if (!hasWaiting) {
                    service->m_reconcileCondition.wait(lock);
                } else if (nextWakeup > now) {
                    const auto waitUs = std::chrono::duration_cast<std::chrono::microseconds>(nextWakeup - now).count();
                    service->m_reconcileCondition.wait_for(lock, static_cast<int64_t>(waitUs));
                }
            }
        }

        // D5.3-3: 检查 Job 终态或会话失效
        const auto jobRecord = service->m_jobRegistry.FindJob(jobId);
        if (!jobRecord.has_value() || IsTerminal(jobRecord->state)) {
            service->RemoveReconcileItem(jobId);
            continue;
        }
        if (!service->m_workerService.IsWorkerAvailable(target.endpoint, target.workerInstanceId)) {
            service->m_jobRegistry.FailJobsForWorker(target.endpoint, target.workerInstanceId, "绑定 Worker 已失效");
            service->RemoveReconcileItem(jobId);
            continue;
        }

        // D5.3-4: 不持锁调用 port.startTask；异常不得终止对账线程
        const StartTaskResult result = service->CallStartNoThrow(target, command, "后台对账");

        // D5.3-5: 应用结果
        if (result.status == WorkerCallStatus::kOk) {
            service->m_jobRegistry.ApplyDispatchAccepted(jobId, target);
            service->RemoveReconcileItem(jobId);
        } else if (result.status == WorkerCallStatus::kIndeterminate) {
            std::lock_guard<bthread::Mutex> lock(service->m_reconcileMutex);
            auto iter = service->m_reconcileItems.find(jobId);
            if (iter != service->m_reconcileItems.end()) {
                if (!service->m_running.load(std::memory_order_acquire)) {
                    iter->second.phase = ReconcilePhase::kWaiting;
                } else {
                    iter->second.reconcileAttempts++;
                    iter->second.phase = ReconcilePhase::kWaiting;
                    iter->second.nextAttemptAt =
                        std::chrono::steady_clock::now() + service->ComputeBackoff(iter->second.reconcileAttempts);
                }
            }
        } else {
            service->InvalidateOnInstanceMismatch(result.status, target);
            if (result.status == WorkerCallStatus::kInstanceMismatch) {
                service->RemoveReconcileItemsForTarget(target);
            } else {
                service->m_jobRegistry.ApplyDispatchFailureIfPending(jobId, result.message);
                service->RemoveReconcileItem(jobId);
            }
        }
    }
    return nullptr;
}

}  // namespace dcp
