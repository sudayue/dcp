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
#include "Util/Callback.h"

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

WorkerExecutionFailureReason TaskCoordinator::StartTask(const dcp::v1::StartTaskRequest& request,
                                                        dcp::v1::StartTaskResponse* response)
{
    const nlohmann::json payload = nlohmann::json::parse(request.payload_json(), nullptr, false);
    if (request.job_id().empty() || !IsValidRouteKey(request.route_key()) || payload.is_discarded() ||
        !payload.is_object()) {
        WriteStatus(dcp::v1::OPERATION_CODE_INVALID_ARGUMENT, "任务字段无效", response->mutable_status());
        return WorkerExecutionFailureReason::kRejected;
    }

    const RequestFingerprint requestFingerprint = FingerprintRequest(request.route_key(), request.payload_json());
    const auto writeExistingResult = [&](const OwnedTaskBinding& existing) {
        const bool isSameTask =
            existing.snapshot.routeKey == request.route_key() && existing.requestFingerprint == requestFingerprint;
        WriteStatus(isSameTask ? existing.snapshot.startStatusCode : dcp::v1::OPERATION_CODE_ALREADY_EXISTS,
                    isSameTask ? existing.snapshot.startStatusMessage : "job_id 已绑定不同任务",
                    response->mutable_status());
        return isSameTask ? existing.snapshot.startFailureReason : WorkerExecutionFailureReason::kRejected;
    };

    {
        std::unique_lock<bthread::Mutex> lock(m_mutex);
        CleanupTerminalNoLock(m_options.clockNow());
        auto existing = m_bindings.find(request.job_id());
        while (existing != m_bindings.end() && existing->second.snapshot.phase == TaskBindingPhase::kDispatching) {
            m_bindingCondition.wait(lock);
            existing = m_bindings.find(request.job_id());
        }
        if (existing != m_bindings.end()) {
            return writeExistingResult(existing->second);
        }
    }

    const std::optional<PluginExecutionTarget> target = m_selectTarget(request.route_key());
    if (!target.has_value()) {
        WriteStatus(dcp::v1::OPERATION_CODE_NOT_FOUND, "route_key 无可用 Plugin 实例", response->mutable_status());
        return WorkerExecutionFailureReason::kRejected;
    }

    std::optional<ExecutionPermit> permit = m_capacity.TryAcquire();
    if (!permit.has_value()) {
        WriteStatus(dcp::v1::OPERATION_CODE_UNAVAILABLE, "Worker 任务容量已满", response->mutable_status());
        return WorkerExecutionFailureReason::kCapacityExhausted;
    }

    {
        std::unique_lock<bthread::Mutex> lock(m_mutex);
        CleanupTerminalNoLock(m_options.clockNow());
        auto existing = m_bindings.find(request.job_id());
        while (existing != m_bindings.end() && existing->second.snapshot.phase == TaskBindingPhase::kDispatching) {
            permit.reset();  // 等待期间释放未提交容量，避免同 job 重试额外占用
            m_bindingCondition.wait(lock);
            existing = m_bindings.find(request.job_id());
        }
        if (existing != m_bindings.end()) {
            return writeExistingResult(existing->second);
        }
        if (!permit.has_value()) {
            permit = m_capacity.TryAcquire();
            if (!permit.has_value()) {
                WriteStatus(dcp::v1::OPERATION_CODE_UNAVAILABLE, "Worker 任务容量已满", response->mutable_status());
                return WorkerExecutionFailureReason::kCapacityExhausted;
            }
        }
        OwnedTaskBinding binding;
        binding.snapshot.jobId = request.job_id();
        binding.snapshot.routeKey = target->routeKey;
        binding.snapshot.instanceId = target->instanceId;
        binding.snapshot.rpcEndpoint = target->rpcEndpoint;
        binding.requestFingerprint = requestFingerprint;
        binding.permit = std::move(*permit);
        m_bindings.emplace(binding.snapshot.jobId, std::move(binding));
    }

    ExecutionStartDispatchResult startResult;
    try {
        startResult = m_startExecution(*target, request.job_id(), request.payload_json());
    } catch (const std::exception& error) {
        PublishUpdate(FailTask(request.job_id(), std::string("执行分发异常: ") + error.what()));
        WriteStatus(dcp::v1::OPERATION_CODE_INTERNAL_ERROR, "执行分发异常", response->mutable_status());
        return WorkerExecutionFailureReason::kInternal;
    } catch (...) {
        PublishUpdate(FailTask(request.job_id(), "执行分发未知异常"));
        WriteStatus(dcp::v1::OPERATION_CODE_INTERNAL_ERROR, "执行分发异常", response->mutable_status());
        return WorkerExecutionFailureReason::kInternal;
    }
    if (startResult.status == ExecutionStartDispatchStatus::kRejected) {
        const std::string rejectionMessage = startResult.message.empty() ? "Plugin 拒绝启动任务" : startResult.message;
        PublishUpdate(FailTask(request.job_id(), rejectionMessage));
        WriteStatus(dcp::v1::OPERATION_CODE_UNAVAILABLE, rejectionMessage, response->mutable_status());
        return WorkerExecutionFailureReason::kRejected;
    }
    const std::string message =
        startResult.status == ExecutionStartDispatchStatus::kUncertain ? "任务已绑定，等待原实例确认" : "任务已接受";
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        const auto binding = m_bindings.find(request.job_id());
        if (binding == m_bindings.end()) {
            WriteStatus(dcp::v1::OPERATION_CODE_INTERNAL_ERROR, "任务绑定在分发期间丢失", response->mutable_status());
            m_bindingCondition.notify_all();
            return WorkerExecutionFailureReason::kInternal;
        }
        if (binding->second.snapshot.phase == TaskBindingPhase::kTerminal) {
            WriteStatus(binding->second.snapshot.startStatusCode, binding->second.snapshot.startStatusMessage,
                        response->mutable_status());
            m_bindingCondition.notify_all();
            return binding->second.snapshot.startFailureReason;
        }
        binding->second.snapshot.phase = TaskBindingPhase::kQuerying;
        binding->second.snapshot.startStatusCode = dcp::v1::OPERATION_CODE_OK;
        binding->second.snapshot.startStatusMessage = message;
        binding->second.snapshot.startFailureReason = WorkerExecutionFailureReason::kNone;
    }
    m_bindingCondition.notify_all();
    WriteStatus(dcp::v1::OPERATION_CODE_OK, message, response->mutable_status());
    return WorkerExecutionFailureReason::kNone;
}

void TaskCoordinator::GetTask(const dcp::v1::GetTaskRequest& request, dcp::v1::GetTaskResponse* response)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    CleanupTerminalNoLock(m_options.clockNow());
    const auto binding = m_bindings.find(request.job_id());
    if (binding == m_bindings.end()) {
        WriteStatus(dcp::v1::OPERATION_CODE_NOT_FOUND, "任务不存在", response->mutable_status());
        return;
    }
    WriteStatus(dcp::v1::OPERATION_CODE_OK, "ok", response->mutable_status());
    response->set_job_id(binding->second.snapshot.jobId);
    response->set_state(binding->second.snapshot.state);
    response->set_progress_percent(binding->second.snapshot.progressPercent);
    response->mutable_result()->CopyFrom(binding->second.snapshot.result);
    response->set_error_message(binding->second.snapshot.errorMessage);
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

bool TaskCoordinator::IsTerminal(dcp::v1::JobState state)
{
    return state == dcp::v1::JOB_STATE_SUCCEEDED || state == dcp::v1::JOB_STATE_FAILED;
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

dcp::v1::JobState TaskCoordinator::MapExecutionState(dcp::plugin::v1::ExecutionState state)
{
    switch (state) {
        case dcp::plugin::v1::EXECUTION_STATE_PENDING:
            return dcp::v1::JOB_STATE_PENDING;
        case dcp::plugin::v1::EXECUTION_STATE_RUNNING:
            return dcp::v1::JOB_STATE_RUNNING;
        case dcp::plugin::v1::EXECUTION_STATE_SUCCEEDED:
            return dcp::v1::JOB_STATE_SUCCEEDED;
        case dcp::plugin::v1::EXECUTION_STATE_FAILED:
            return dcp::v1::JOB_STATE_FAILED;
        case dcp::plugin::v1::EXECUTION_STATE_UNSPECIFIED:
            return dcp::v1::JOB_STATE_UNSPECIFIED;
        default:
            return dcp::v1::JOB_STATE_UNSPECIFIED;
    }
}

void TaskCoordinator::WriteStatus(dcp::v1::OperationCode code, const std::string& message,
                                  dcp::v1::OperationStatus* status)
{
    status->set_code(code);
    status->set_message(message);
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
    const dcp::v1::JobState nextState = MapExecutionState(queryResult.state);
    const bool validTransition = current.state == dcp::v1::JOB_STATE_PENDING
                                     ? nextState == dcp::v1::JOB_STATE_PENDING ||
                                           nextState == dcp::v1::JOB_STATE_RUNNING || IsTerminal(nextState)
                                     : current.state == dcp::v1::JOB_STATE_RUNNING &&
                                           (nextState == dcp::v1::JOB_STATE_RUNNING || IsTerminal(nextState));
    if (!validTransition || queryResult.progressPercent > 100 ||
        queryResult.progressPercent < current.progressPercent ||
        (nextState == dcp::v1::JOB_STATE_FAILED && queryResult.errorMessage.empty())) {
        BindingUpdate update;
        update.invalidResult = true;
        return update;
    }
    current.consecutiveQueryFailures = 0;
    if (nextState == current.state && queryResult.progressPercent == current.progressPercent) {
        return {};
    }
    const std::size_t resultBytes = queryResult.result.ByteSizeLong();
    const bool oversizedResult = resultBytes > m_options.maxResultBytesPerTask;
    current.state = oversizedResult ? dcp::v1::JOB_STATE_FAILED : nextState;
    current.progressPercent = queryResult.progressPercent;
    if (oversizedResult) {
        current.progressPercent = 100;
        current.result.Clear();
        current.errorMessage = "任务结果超过 Worker 保留上限";
    } else {
        current.result.CopyFrom(queryResult.result);
        current.errorMessage = queryResult.errorMessage;
    }
    WorkerTaskEvent event{current.jobId,  current.state,        current.progressPercent,
                          current.result, current.errorMessage, current.nextEventRevision++};
    BindingUpdate update;
    update.event = std::move(event);
    if (IsTerminal(current.state)) {
        ownedBinding.resultBytes = current.result.ByteSizeLong();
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
    current.state = dcp::v1::JOB_STATE_FAILED;
    current.progressPercent = 100;
    current.result.Clear();
    current.errorMessage = errorMessage;
    if (completedDispatch) {
        current.startStatusCode = dcp::v1::OPERATION_CODE_UNAVAILABLE;
        current.startStatusMessage = errorMessage;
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
