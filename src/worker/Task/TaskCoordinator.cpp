/**
 * @file TaskCoordinator.cpp
 * @brief Worker 异步任务绑定与状态协调器实现
 */

#include "TaskCoordinator.h"

#include <algorithm>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "Protocol/ProtocolValidation.h"
#include "Callback.h"

namespace dcp {

TaskCoordinator::TaskCoordinator(TaskCoordinatorOptions options, TaskCapacity& capacity,
                                 SelectTargetFunction selectTarget, StartExecutionFunction startExecution,
                                 QueryExecutionFunction queryExecution)
    : m_options(std::move(options)),
      m_capacity(capacity),
      m_selectTarget(std::move(selectTarget)),
      m_startExecution(std::move(startExecution)),
      m_queryExecution(std::move(queryExecution))
{
    m_options.pollInterval = std::max(std::chrono::milliseconds(1), m_options.pollInterval);
    m_options.maxConcurrentPolls = std::max<std::size_t>(1, m_options.maxConcurrentPolls);
    m_options.maxPollsPerCycle = std::max<std::size_t>(1, m_options.maxPollsPerCycle);
    m_options.queryFailureThreshold = std::max<std::uint32_t>(1, m_options.queryFailureThreshold);
    m_options.terminalRetention = std::max(std::chrono::milliseconds(0), m_options.terminalRetention);
    m_options.cleanupBatchSize = std::max<std::size_t>(1, m_options.cleanupBatchSize);
    if (!m_options.clockNow) {
        m_options.clockNow = []() { return std::chrono::steady_clock::now(); };
    }
}

TaskCoordinator::~TaskCoordinator()
{
    Stop();
}

bool TaskCoordinator::Start()
{
    bool expected = false;
    if (!m_running.compare_exchange_strong(expected, true)) {
        return true;
    }
    if (bthread_start_background(&m_monitorBthread, nullptr, &TaskCoordinator::MonitorRoutine, this) != 0) {
        m_running.store(false);
        return false;
    }
    m_monitorStarted = true;
    return true;
}

void TaskCoordinator::Stop()
{
    {
        std::lock_guard<bthread::Mutex> lock(m_waitMutex);
        m_running.store(false, std::memory_order_release);
    }
    m_waitCondition.notify_all();
    if (m_monitorStarted) {
        bthread_join(m_monitorBthread, nullptr);
        m_monitorStarted = false;
    }
    std::unordered_map<std::string, OwnedTaskBinding> releasedBindings;
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        releasedBindings.swap(m_bindings);
        m_terminalOrder.clear();
        m_totalResultBytes = 0;
    }
    m_bindingCondition.notify_all();
}

TaskStartResult TaskCoordinator::StartTask(const TaskStartCommand& command)
{
    TaskStartResult result;
    const nlohmann::json payload = nlohmann::json::parse(command.payloadJson, nullptr, false);
    if (command.jobId.empty() || !IsValidRouteKey(command.routeKey) || payload.is_discarded() ||
        !payload.is_object()) {
        WriteStatus(ResultCode::kInvalidArgument, "任务字段无效", result.status);
        result.failureReason = WorkerExecutionFailureReason::kRejected;
        return result;
    }

    const RequestFingerprint requestFingerprint = FingerprintRequest(command.routeKey, command.payloadJson);
    const auto writeExistingResult = [&](const OwnedTaskBinding& existing) {
        const bool isSameTask =
            existing.snapshot.routeKey == command.routeKey && existing.requestFingerprint == requestFingerprint;
        if (isSameTask) {
            result.status = existing.snapshot.startStatus;
            result.failureReason = existing.snapshot.startFailureReason;
        } else {
            WriteStatus(ResultCode::kAlreadyExists, "job_id 已绑定不同任务", result.status);
            result.failureReason = WorkerExecutionFailureReason::kRejected;
        }
    };

    {
        std::unique_lock<bthread::Mutex> lock(m_mutex);
        CleanupTerminalNoLock(m_options.clockNow());
        auto existing = m_bindings.find(command.jobId);
        while (existing != m_bindings.end() && existing->second.snapshot.phase == TaskBindingPhase::kDispatching) {
            m_bindingCondition.wait(lock);
            existing = m_bindings.find(command.jobId);
        }
        if (existing != m_bindings.end()) {
            writeExistingResult(existing->second);
            return result;
        }
        // 锁内创建 dispatch reservation（kDispatching 占位）：并发同 job 请求在此等待同一结果，
        // 不再在锁外申请容量而返回 CapacityExhausted。target 与 permit 由 owner 在锁外获取后回填。
        OwnedTaskBinding binding;
        binding.snapshot.jobId = command.jobId;
        binding.snapshot.routeKey = command.routeKey;
        binding.requestFingerprint = requestFingerprint;
        m_bindings.emplace(command.jobId, std::move(binding));
    }

    // 仅 reservation owner：选择 Plugin 实例（锁外，避免持锁跨子系统）
    const std::optional<PluginExecutionTarget> target = m_selectTarget(command.routeKey);
    if (!target.has_value()) {
        const ResultStatus status{ResultCode::kNotFound, "route_key 无可用 Plugin 实例"};
        FailReservation(command.jobId, status, WorkerExecutionFailureReason::kRejected);
        result.status = status;
        result.failureReason = WorkerExecutionFailureReason::kRejected;
        return result;
    }

    // 仅 reservation owner：申请共享容量（锁外）
    std::optional<ExecutionPermit> permit = m_capacity.TryAcquire();
    if (!permit.has_value()) {
        const ResultStatus status{ResultCode::kUnavailable, "Worker 任务容量已满"};
        FailReservation(command.jobId, status, WorkerExecutionFailureReason::kCapacityExhausted);
        result.status = status;
        result.failureReason = WorkerExecutionFailureReason::kCapacityExhausted;
        return result;
    }

    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        const auto binding = m_bindings.find(command.jobId);
        if (binding == m_bindings.end() || binding->second.snapshot.phase == TaskBindingPhase::kTerminal) {
            // reservation 在回填前已丢失或被终结（防御性）
            if (binding != m_bindings.end()) {
                result.status = binding->second.snapshot.startStatus;
                result.failureReason = binding->second.snapshot.startFailureReason;
            } else {
                WriteStatus(ResultCode::kInternalError, "任务绑定在分发期间丢失", result.status);
                result.failureReason = WorkerExecutionFailureReason::kInternal;
            }
            m_bindingCondition.notify_all();
            return result;
        }
        binding->second.snapshot.instanceId = target->instanceId;
        binding->second.snapshot.rpcEndpoint = target->rpcEndpoint;
        binding->second.permit = std::move(*permit);
    }

    ExecutionStartDispatchResult startResult;
    try {
        startResult = m_startExecution(*target, command.jobId, command.payloadJson);
    } catch (const std::exception& error) {
        PublishUpdate(FailTask(command.jobId, std::string("执行分发异常: ") + error.what()));
        WriteStatus(ResultCode::kInternalError, "执行分发异常", result.status);
        result.failureReason = WorkerExecutionFailureReason::kInternal;
        return result;
    } catch (...) {
        PublishUpdate(FailTask(command.jobId, "执行分发未知异常"));
        WriteStatus(ResultCode::kInternalError, "执行分发异常", result.status);
        result.failureReason = WorkerExecutionFailureReason::kInternal;
        return result;
    }
    if (startResult.status == ExecutionStartDispatchStatus::kRejected) {
        const std::string rejectionMessage = startResult.message.empty() ? "Plugin 拒绝启动任务" : startResult.message;
        PublishUpdate(FailTask(command.jobId, rejectionMessage));
        WriteStatus(ResultCode::kUnavailable, rejectionMessage, result.status);
        result.failureReason = WorkerExecutionFailureReason::kRejected;
        return result;
    }
    const std::string message =
        startResult.status == ExecutionStartDispatchStatus::kUncertain ? "任务已绑定，等待原实例确认" : "任务已接受";
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        const auto binding = m_bindings.find(command.jobId);
        if (binding == m_bindings.end()) {
            WriteStatus(ResultCode::kInternalError, "任务绑定在分发期间丢失", result.status);
            result.failureReason = WorkerExecutionFailureReason::kInternal;
            m_bindingCondition.notify_all();
            return result;
        }
        if (binding->second.snapshot.phase == TaskBindingPhase::kTerminal) {
            result.status = binding->second.snapshot.startStatus;
            result.failureReason = binding->second.snapshot.startFailureReason;
            m_bindingCondition.notify_all();
            return result;
        }
        binding->second.snapshot.phase = TaskBindingPhase::kQuerying;
        WriteStatus(ResultCode::kOk, message, binding->second.snapshot.startStatus);
        binding->second.snapshot.startFailureReason = WorkerExecutionFailureReason::kNone;
    }
    m_bindingCondition.notify_all();
    WriteStatus(ResultCode::kOk, message, result.status);
    result.failureReason = WorkerExecutionFailureReason::kNone;
    return result;
}

TaskQueryResult TaskCoordinator::GetTask(const TaskQuery& query)
{
    TaskQueryResult result;
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    CleanupTerminalNoLock(m_options.clockNow());
    const auto binding = m_bindings.find(query.jobId);
    if (binding == m_bindings.end()) {
        WriteStatus(ResultCode::kNotFound, "任务不存在", result.status);
        return result;
    }
    WriteStatus(ResultCode::kOk, "ok", result.status);
    result.jobId = binding->second.snapshot.jobId;
    result.state = binding->second.snapshot.state;
    result.progressPercent = binding->second.snapshot.progressPercent;
    result.resultJson = binding->second.snapshot.result;
    result.errorMessage = binding->second.snapshot.errorMessage;
    return result;
}

void TaskCoordinator::FailBindingsForInstance(const std::string& instanceId, const std::string& errorMessage)
{
    std::vector<std::string> jobIds;
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        for (const auto& binding : m_bindings) {
            if (binding.second.snapshot.instanceId == instanceId && !IsTerminal(binding.second.snapshot.state)) {
                jobIds.push_back(binding.first);
            }
        }
    }
    for (const auto& jobId : jobIds) {
        PublishUpdate(FailTask(jobId, errorMessage));
    }
}

std::optional<TaskBindingSnapshot> TaskCoordinator::FindBinding(const std::string& jobId) const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto binding = m_bindings.find(jobId);
    return binding == m_bindings.end() ? std::nullopt : std::optional<TaskBindingSnapshot>(binding->second.snapshot);
}

void TaskCoordinator::SetEventCallback(EventCallback callback)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    m_eventCallback = std::move(callback);
}

void TaskCoordinator::SetInstanceUnhealthyCallback(InstanceUnhealthyCallback callback)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    m_instanceUnhealthyCallback = std::move(callback);
}

bool TaskCoordinator::IsTerminal(TaskExecutionState state)
{
    return state == TaskExecutionState::kSucceeded || state == TaskExecutionState::kFailed;
}

TaskCoordinator::RequestFingerprint TaskCoordinator::FingerprintRequest(const std::string& routeKey,
                                                                        const std::string& payloadJson)
{
    constexpr std::uint64_t kFnvPrime = 1099511628211ULL;
    constexpr std::array<std::uint64_t, 2> kSeeds = {1469598103934665603ULL, 7809847782465536322ULL};
    RequestFingerprint fingerprint;
    fingerprint.values = kSeeds;
    fingerprint.payloadBytes = payloadJson.size();
    const auto append = [&](std::string_view value) {
        for (const unsigned char byte : value) {
            fingerprint.values[0] = (fingerprint.values[0] ^ byte) * kFnvPrime;
            fingerprint.values[1] = (fingerprint.values[1] + byte) * kFnvPrime;
        }
    };
    append(routeKey);
    fingerprint.values[0] = (fingerprint.values[0] ^ 0U) * kFnvPrime;
    fingerprint.values[1] = (fingerprint.values[1] + 0U) * kFnvPrime;
    append(payloadJson);
    return fingerprint;
}

void TaskCoordinator::WriteStatus(ResultCode code, const std::string& message, ResultStatus& status)
{
    status.code = code;
    status.message = message;
}

void* TaskCoordinator::MonitorRoutine(void* argument)
{
    auto* coordinator = static_cast<TaskCoordinator*>(argument);
    while (coordinator->m_running.load(std::memory_order_acquire)) {
        coordinator->PollOnceImpl(true);
        std::unique_lock<bthread::Mutex> lock(coordinator->m_waitMutex);
        coordinator->m_waitCondition.wait_for(lock,
                                              static_cast<int64_t>(coordinator->m_options.pollInterval.count()) * 1000);
    }
    return nullptr;
}

void TaskCoordinator::PollOnce()
{
    PollOnceImpl(false);
}

void TaskCoordinator::PollOnceImpl(bool stopAware)
{
    std::map<std::string, std::deque<PollTarget>> bindingsByInstance;
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        for (const auto& binding : m_bindings) {
            if (binding.second.snapshot.phase == TaskBindingPhase::kQuerying) {
                PollTarget pollTarget{binding.first,
                                      {binding.second.snapshot.routeKey, binding.second.snapshot.instanceId,
                                       binding.second.snapshot.rpcEndpoint}};
                bindingsByInstance[pollTarget.target.instanceId].push_back(std::move(pollTarget));
            }
        }
    }

    std::vector<PollTarget> selectedTargets;
    selectedTargets.reserve(m_options.maxPollsPerCycle);
    while (!bindingsByInstance.empty() && selectedTargets.size() < m_options.maxPollsPerCycle) {
        for (auto instance = bindingsByInstance.begin(); instance != bindingsByInstance.end();) {
            selectedTargets.push_back(std::move(instance->second.front()));
            instance->second.pop_front();
            if (instance->second.empty()) {
                instance = bindingsByInstance.erase(instance);
            } else {
                ++instance;
            }
            if (selectedTargets.size() >= m_options.maxPollsPerCycle) {
                break;
            }
        }
    }

    for (std::size_t windowStart = 0; windowStart < selectedTargets.size();
         windowStart += m_options.maxConcurrentPolls) {
        if (stopAware && !m_running.load(std::memory_order_acquire)) {
            break;
        }
        const std::size_t windowEnd = std::min(selectedTargets.size(), windowStart + m_options.maxConcurrentPolls);
        std::vector<PollContext> contexts(windowEnd - windowStart);
        std::vector<bthread_t> bthreads(windowEnd - windowStart);
        std::vector<bool> started(windowEnd - windowStart, false);
        for (std::size_t index = windowStart; index < windowEnd; ++index) {
            const std::size_t contextIndex = index - windowStart;
            contexts[contextIndex] = {this, selectedTargets[index]};
            if (bthread_start_background(&bthreads[contextIndex], nullptr, &TaskCoordinator::PollBindingRoutine,
                                         &contexts[contextIndex]) == 0) {
                started[contextIndex] = true;
            } else {
                PollBinding(selectedTargets[index]);
            }
        }
        for (std::size_t index = 0; index < started.size(); ++index) {
            if (started[index]) {
                bthread_join(bthreads[index], nullptr);
            }
        }
    }
}

void* TaskCoordinator::PollBindingRoutine(void* argument)
{
    auto* context = static_cast<PollContext*>(argument);
    context->coordinator->PollBinding(context->pollTarget);
    return nullptr;
}

void TaskCoordinator::PollBinding(const PollTarget& pollTarget)
{
    const ExecutionQueryResult queryResult = m_queryExecution(pollTarget.target, pollTarget.jobId);
    if (queryResult.status == ExecutionQueryStatus::kFound) {
        BindingUpdate update = ApplyQueryResult(pollTarget.jobId, queryResult);
        if (update.invalidResult) {
            HandleQueryFailure(pollTarget.jobId, pollTarget.target);
        } else {
            PublishUpdate(std::move(update));
        }
        return;
    }
    if (queryResult.status == ExecutionQueryStatus::kNotFound) {
        PublishUpdate(FailTask(pollTarget.jobId, "原 Plugin 实例中不存在 Execution"));
        return;
    }
    HandleQueryFailure(pollTarget.jobId, pollTarget.target);
}

void TaskCoordinator::HandleQueryFailure(const std::string& jobId, const PluginExecutionTarget& target)
{
    InstanceUnhealthyCallback unhealthyCallback;
    bool reachedThreshold = false;
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        const auto binding = m_bindings.find(jobId);
        if (binding != m_bindings.end() && binding->second.snapshot.phase == TaskBindingPhase::kQuerying) {
            ++binding->second.snapshot.consecutiveQueryFailures;
            reachedThreshold = binding->second.snapshot.consecutiveQueryFailures >= m_options.queryFailureThreshold;
            unhealthyCallback = m_instanceUnhealthyCallback;
        }
    }
    if (!reachedThreshold) {
        return;
    }
    InvokeCallbackNoThrow("TaskCoordinator.InstanceUnhealthy", unhealthyCallback, target);
    PublishUpdate(FailTask(jobId, "查询 Plugin Execution 连续失败"));
}

TaskCoordinator::BindingUpdate TaskCoordinator::ApplyQueryResult(const std::string& jobId,
                                                                 const ExecutionQueryResult& queryResult)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto binding = m_bindings.find(jobId);
    if (binding == m_bindings.end() || binding->second.snapshot.phase != TaskBindingPhase::kQuerying) {
        return {};
    }
    OwnedTaskBinding& ownedBinding = binding->second;
    TaskBindingSnapshot& current = ownedBinding.snapshot;
    const TaskExecutionState nextState = queryResult.state;
    const bool validTransition = current.state == TaskExecutionState::kPending
                                     ? nextState == TaskExecutionState::kPending ||
                                           nextState == TaskExecutionState::kRunning || IsTerminal(nextState)
                                     : current.state == TaskExecutionState::kRunning &&
                                           (nextState == TaskExecutionState::kRunning || IsTerminal(nextState));
    if (!validTransition || queryResult.progressPercent > 100 ||
        queryResult.progressPercent < current.progressPercent ||
        (nextState == TaskExecutionState::kFailed && queryResult.errorMessage.empty())) {
        BindingUpdate update;
        update.invalidResult = true;
        return update;
    }
    current.consecutiveQueryFailures = 0;
    if (nextState == current.state && queryResult.progressPercent == current.progressPercent) {
        return {};
    }
    const std::size_t resultBytes = queryResult.result.size();
    const bool oversizedResult = resultBytes > m_options.maxResultBytesPerTask;
    current.state = oversizedResult ? TaskExecutionState::kFailed : nextState;
    current.progressPercent = queryResult.progressPercent;
    if (oversizedResult) {
        current.progressPercent = 100;
        current.result.clear();
        current.errorMessage = "任务结果超过 Worker 保留上限";
    } else {
        current.result = queryResult.result;
        current.errorMessage = queryResult.errorMessage;
    }
    WorkerTaskEvent event{current.jobId,  current.state,        current.progressPercent,
                          current.result, current.errorMessage, current.nextEventRevision++};
    BindingUpdate update;
    update.event = std::move(event);
    if (IsTerminal(current.state)) {
        ownedBinding.resultBytes = current.result.size();
        MarkTerminalNoLock(&ownedBinding, &update);
        CleanupTerminalNoLock(m_options.clockNow());
    }
    return update;
}

TaskCoordinator::BindingUpdate TaskCoordinator::FailTask(const std::string& jobId, const std::string& errorMessage)
{
    std::unique_lock<bthread::Mutex> lock(m_mutex);
    const auto binding = m_bindings.find(jobId);
    if (binding == m_bindings.end() || binding->second.snapshot.phase == TaskBindingPhase::kTerminal) {
        return {};
    }
    OwnedTaskBinding& ownedBinding = binding->second;
    TaskBindingSnapshot& current = ownedBinding.snapshot;
    const bool completedDispatch = current.phase == TaskBindingPhase::kDispatching;
    current.state = TaskExecutionState::kFailed;
    current.progressPercent = 100;
    current.result.clear();
    current.errorMessage = errorMessage;
    if (completedDispatch) {
        WriteStatus(ResultCode::kUnavailable, errorMessage, current.startStatus);
        current.startFailureReason = WorkerExecutionFailureReason::kRejected;
    }
    WorkerTaskEvent event{current.jobId,  current.state,        current.progressPercent,
                          current.result, current.errorMessage, current.nextEventRevision++};
    BindingUpdate update;
    update.event = std::move(event);
    MarkTerminalNoLock(&ownedBinding, &update);
    CleanupTerminalNoLock(m_options.clockNow());
    lock.unlock();
    if (completedDispatch) {
        m_bindingCondition.notify_all();
    }
    return update;
}

void TaskCoordinator::FailReservation(const std::string& jobId, const ResultStatus& status,
                                      WorkerExecutionFailureReason failureReason)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto binding = m_bindings.find(jobId);
    if (binding == m_bindings.end() || binding->second.snapshot.phase != TaskBindingPhase::kDispatching) {
        return;
    }
    binding->second.snapshot.phase = TaskBindingPhase::kTerminal;
    binding->second.snapshot.state = TaskExecutionState::kFailed;
    binding->second.snapshot.progressPercent = 100;
    binding->second.snapshot.startStatus = status;
    binding->second.snapshot.startFailureReason = failureReason;
    binding->second.terminalAt = m_options.clockNow();
    m_terminalOrder.push_back(jobId);
    m_bindingCondition.notify_all();
}

void TaskCoordinator::PublishUpdate(BindingUpdate update)
{
    EventCallback eventCallback;
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        eventCallback = m_eventCallback;
    }
    if (update.event.has_value()) {
        InvokeCallbackNoThrow("TaskCoordinator.TaskEvent", eventCallback, *update.event);
    }
}

void TaskCoordinator::CleanupTerminalNoLock(std::chrono::steady_clock::time_point now)
{
    std::size_t removedCount = 0;
    while (!m_terminalOrder.empty() && removedCount < m_options.cleanupBatchSize) {
        const auto binding = m_bindings.find(m_terminalOrder.front());
        if (binding == m_bindings.end() || binding->second.snapshot.phase != TaskBindingPhase::kTerminal) {
            m_terminalOrder.pop_front();
            continue;
        }
        const bool retentionExpired = binding->second.terminalAt + m_options.terminalRetention <= now;
        const bool countExceeded = m_terminalOrder.size() > m_options.maxTerminalTasks;
        const bool bytesExceeded = m_totalResultBytes > m_options.maxTotalResultBytes;
        if (!retentionExpired && !countExceeded && !bytesExceeded) {
            break;
        }
        m_totalResultBytes -= binding->second.resultBytes;
        m_bindings.erase(binding);
        m_terminalOrder.pop_front();
        ++removedCount;
    }
}

void TaskCoordinator::MarkTerminalNoLock(OwnedTaskBinding* binding, BindingUpdate* update)
{
    binding->snapshot.phase = TaskBindingPhase::kTerminal;
    binding->terminalAt = m_options.clockNow();
    m_totalResultBytes += binding->resultBytes;
    m_terminalOrder.push_back(binding->snapshot.jobId);
    update->releasedPermit.emplace(std::move(binding->permit));
}

}  // namespace dcp
