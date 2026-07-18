/**
 * @file TaskCoordinator.cpp
 * @brief Worker 异步任务绑定与状态协调器实现
 */

#include "TaskCoordinator.h"

#include <algorithm>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "Protocol/ProtocolValidation.h"

namespace dcp {

TaskCoordinator::TaskCoordinator(TaskCoordinatorOptions options, SelectTargetFunction selectTarget,
                                 StartExecutionFunction startExecution, QueryExecutionFunction queryExecution)
    : m_options(std::move(options)),
      m_selectTarget(std::move(selectTarget)),
      m_startExecution(std::move(startExecution)),
      m_queryExecution(std::move(queryExecution))
{
    m_options.maxTasks = std::max<std::size_t>(1, m_options.maxTasks);
    m_options.pollInterval = std::max(std::chrono::milliseconds(1), m_options.pollInterval);
    m_options.queryFailureThreshold = std::max<std::uint32_t>(1, m_options.queryFailureThreshold);
}

TaskCoordinator::~TaskCoordinator()
{
    Stop();
}

void TaskCoordinator::Start()
{
    bool expected = false;
    if (!m_running.compare_exchange_strong(expected, true)) {
        return;
    }
    if (bthread_start_background(&m_monitorBthread, nullptr, &TaskCoordinator::MonitorRoutine, this) != 0) {
        m_running.store(false);
        return;
    }
    m_monitorStarted = true;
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
}

void TaskCoordinator::StartTask(const dcp::v1::StartTaskRequest& request, dcp::v1::StartTaskResponse* response)
{
    const nlohmann::json payload = nlohmann::json::parse(request.payload_json(), nullptr, false);
    if (request.job_id().empty() || !IsValidRouteKey(request.route_key()) || payload.is_discarded() ||
        !payload.is_object()) {
        WriteStatus(dcp::v1::OPERATION_CODE_INVALID_ARGUMENT, "任务字段无效", response->mutable_status());
        return;
    }

    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        const auto existing = m_bindings.find(request.job_id());
        if (existing != m_bindings.end()) {
            const bool isSameTask = existing->second.routeKey == request.route_key() &&
                                    existing->second.payloadJson == request.payload_json();
            WriteStatus(isSameTask ? dcp::v1::OPERATION_CODE_OK : dcp::v1::OPERATION_CODE_ALREADY_EXISTS,
                        isSameTask ? "任务已绑定" : "job_id 已绑定不同任务", response->mutable_status());
            return;
        }
        if (m_activeTasks >= m_options.maxTasks) {
            WriteStatus(dcp::v1::OPERATION_CODE_UNAVAILABLE, "Worker 任务容量已满", response->mutable_status());
            return;
        }
    }

    const std::optional<PluginExecutionTarget> target = m_selectTarget(request.route_key());
    if (!target.has_value()) {
        WriteStatus(dcp::v1::OPERATION_CODE_NOT_FOUND, "route_key 无可用 Plugin 实例", response->mutable_status());
        return;
    }

    LoadChangedCallback loadChangedCallback;
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        const auto existing = m_bindings.find(request.job_id());
        if (existing != m_bindings.end()) {
            const bool isSameTask = existing->second.routeKey == request.route_key() &&
                                    existing->second.payloadJson == request.payload_json();
            WriteStatus(isSameTask ? dcp::v1::OPERATION_CODE_OK : dcp::v1::OPERATION_CODE_ALREADY_EXISTS,
                        isSameTask ? "任务已绑定" : "job_id 已绑定不同任务", response->mutable_status());
            return;
        }
        if (m_activeTasks >= m_options.maxTasks) {
            WriteStatus(dcp::v1::OPERATION_CODE_UNAVAILABLE, "Worker 任务容量已满", response->mutable_status());
            return;
        }
        TaskBinding binding;
        binding.jobId = request.job_id();
        binding.routeKey = target->routeKey;
        binding.pluginId = target->pluginId;
        binding.instanceId = target->instanceId;
        binding.rpcEndpoint = target->rpcEndpoint;
        binding.payloadJson = request.payload_json();
        m_bindings.emplace(binding.jobId, std::move(binding));
        ++m_activeTasks;
        loadChangedCallback = m_loadChangedCallback;
    }
    if (loadChangedCallback) {
        loadChangedCallback();
    }

    const ExecutionStartDispatchResult startResult =
        m_startExecution(*target, request.job_id(), request.payload_json());
    if (startResult.status == ExecutionStartDispatchStatus::kRejected) {
        PublishUpdate(FailTask(request.job_id(), startResult.message));
        WriteStatus(dcp::v1::OPERATION_CODE_UNAVAILABLE, startResult.message, response->mutable_status());
        return;
    }
    const std::string message =
        startResult.status == ExecutionStartDispatchStatus::kUncertain ? "任务已绑定，等待原实例确认" : "任务已接受";
    WriteStatus(dcp::v1::OPERATION_CODE_OK, message, response->mutable_status());
}

void TaskCoordinator::GetTask(const dcp::v1::GetTaskRequest& request, dcp::v1::GetTaskResponse* response) const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto binding = m_bindings.find(request.job_id());
    if (binding == m_bindings.end()) {
        WriteStatus(dcp::v1::OPERATION_CODE_NOT_FOUND, "任务不存在", response->mutable_status());
        return;
    }
    WriteStatus(dcp::v1::OPERATION_CODE_OK, "ok", response->mutable_status());
    response->set_job_id(binding->second.jobId);
    response->set_state(binding->second.state);
    response->set_progress_percent(binding->second.progressPercent);
    response->mutable_result()->CopyFrom(binding->second.result);
    response->set_error_message(binding->second.errorMessage);
}

void TaskCoordinator::FailBindingsForInstance(const std::string& instanceId, const std::string& errorMessage)
{
    std::vector<std::string> jobIds;
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        for (const auto& binding : m_bindings) {
            if (binding.second.instanceId == instanceId && !IsTerminal(binding.second.state)) {
                jobIds.push_back(binding.first);
            }
        }
    }
    for (const auto& jobId : jobIds) {
        PublishUpdate(FailTask(jobId, errorMessage));
    }
}

std::optional<TaskBinding> TaskCoordinator::FindBinding(const std::string& jobId) const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto binding = m_bindings.find(jobId);
    return binding == m_bindings.end() ? std::nullopt : std::optional<TaskBinding>(binding->second);
}

std::size_t TaskCoordinator::ActiveTaskCount() const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_activeTasks;
}

std::size_t TaskCoordinator::MaxTaskCount() const
{
    return m_options.maxTasks;
}

void TaskCoordinator::SetEventCallback(EventCallback callback)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    m_eventCallback = std::move(callback);
}

void TaskCoordinator::SetLoadChangedCallback(LoadChangedCallback callback)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    m_loadChangedCallback = std::move(callback);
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
        coordinator->MonitorOnce();
        std::unique_lock<bthread::Mutex> lock(coordinator->m_waitMutex);
        coordinator->m_waitCondition.wait_for(lock,
                                              static_cast<int64_t>(coordinator->m_options.pollInterval.count()) * 1000);
    }
    return nullptr;
}

void TaskCoordinator::MonitorOnce()
{
    std::vector<std::pair<std::string, PluginExecutionTarget>> activeBindings;
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        for (const auto& binding : m_bindings) {
            if (!IsTerminal(binding.second.state)) {
                activeBindings.push_back({binding.first,
                                          {binding.second.routeKey, binding.second.pluginId, binding.second.instanceId,
                                           binding.second.rpcEndpoint}});
            }
        }
    }

    for (const auto& activeBinding : activeBindings) {
        const ExecutionQueryResult queryResult = m_queryExecution(activeBinding.second, activeBinding.first);
        if (queryResult.status == ExecutionQueryStatus::kFound) {
            PublishUpdate(ApplyQueryResult(activeBinding.first, queryResult));
            continue;
        }
        if (queryResult.status == ExecutionQueryStatus::kNotFound) {
            PublishUpdate(FailTask(activeBinding.first, "原 Plugin 实例中不存在 Execution"));
            continue;
        }

        InstanceUnhealthyCallback unhealthyCallback;
        bool reachedThreshold = false;
        {
            std::lock_guard<bthread::Mutex> lock(m_mutex);
            const auto binding = m_bindings.find(activeBinding.first);
            if (binding != m_bindings.end() && !IsTerminal(binding->second.state)) {
                ++binding->second.consecutiveQueryFailures;
                reachedThreshold = binding->second.consecutiveQueryFailures >= m_options.queryFailureThreshold;
                unhealthyCallback = m_instanceUnhealthyCallback;
            }
        }
        if (reachedThreshold) {
            if (unhealthyCallback) {
                unhealthyCallback(activeBinding.second);
            }
            PublishUpdate(FailTask(activeBinding.first, "查询 Plugin Execution 连续失败"));
        }
    }
}

TaskCoordinator::BindingUpdate TaskCoordinator::ApplyQueryResult(const std::string& jobId,
                                                                 const ExecutionQueryResult& queryResult)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto binding = m_bindings.find(jobId);
    if (binding == m_bindings.end() || IsTerminal(binding->second.state)) {
        return {};
    }
    TaskBinding& current = binding->second;
    current.consecutiveQueryFailures = 0;
    const dcp::v1::JobState nextState = MapExecutionState(queryResult.state);
    if (nextState == dcp::v1::JOB_STATE_UNSPECIFIED ||
        (nextState == current.state && queryResult.progressPercent == current.progressPercent)) {
        return {};
    }
    current.state = nextState;
    current.progressPercent = queryResult.progressPercent;
    current.result.CopyFrom(queryResult.result);
    current.errorMessage = queryResult.errorMessage;
    WorkerTaskEvent event{current.jobId,  current.state,        current.progressPercent,
                          current.result, current.errorMessage, current.nextEventRevision++};
    const bool becameTerminal = IsTerminal(current.state);
    if (becameTerminal) {
        --m_activeTasks;
    }
    return {std::move(event), becameTerminal};
}

TaskCoordinator::BindingUpdate TaskCoordinator::FailTask(const std::string& jobId, const std::string& errorMessage)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto binding = m_bindings.find(jobId);
    if (binding == m_bindings.end() || IsTerminal(binding->second.state)) {
        return {};
    }
    TaskBinding& current = binding->second;
    current.state = dcp::v1::JOB_STATE_FAILED;
    current.progressPercent = 100;
    current.errorMessage = errorMessage;
    --m_activeTasks;
    WorkerTaskEvent event{current.jobId,  current.state,        current.progressPercent,
                          current.result, current.errorMessage, current.nextEventRevision++};
    return {std::move(event), true};
}

void TaskCoordinator::PublishUpdate(BindingUpdate update)
{
    EventCallback eventCallback;
    LoadChangedCallback loadChangedCallback;
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        eventCallback = m_eventCallback;
        if (update.becameTerminal) {
            loadChangedCallback = m_loadChangedCallback;
        }
    }
    if (update.event.has_value() && eventCallback) {
        eventCallback(*update.event);
    }
    if (loadChangedCallback) {
        loadChangedCallback();
    }
}

}  // namespace dcp
