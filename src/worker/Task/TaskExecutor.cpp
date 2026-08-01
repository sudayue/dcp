/**
 * @file TaskExecutor.cpp
 * @brief Worker Task 业务执行入口实现
 */

#include "TaskExecutor.h"

#include <optional>
#include <utility>

#include <nlohmann/json.hpp>

#include "Protocol/ProtocolValidation.h"

namespace dcp {

TaskExecutor::TaskExecutor(PluginService& pluginService, TaskExecutorOptions options)
    : m_pluginService(pluginService), m_taskCapacity(options.maxTasks)
{
    m_taskCoordinator = std::make_unique<TaskCoordinator>(
        std::move(options.taskCoordinator), m_taskCapacity,
        [this](const std::string& routeKey) { return SelectExecutionTarget(routeKey); },
        [this](const PluginExecutionTarget& target, const std::string& jobId, const std::string& payloadJson) {
            return DispatchStartExecution(target, jobId, payloadJson);
        },
        [this](const PluginExecutionTarget& target, const std::string& jobId) {
            return DispatchGetExecution(target, jobId);
        });
    m_taskCoordinator->SetInstanceUnhealthyCallback([this](const PluginExecutionTarget& target) {
        m_pluginService.Evict(target.instanceId, target.rpcEndpoint,
                              worker::PluginRemovalReason::kExecutionQueryFailed);
    });
    m_pluginService.SetRemovedCallback([this](const worker::PluginRemoved& removed) { HandlePluginRemoved(removed); });
}

TaskExecutor::~TaskExecutor()
{
    Stop();
    m_pluginService.SetRemovedCallback(nullptr);
}

bool TaskExecutor::Start()
{
    return m_taskCoordinator->Start();
}

void TaskExecutor::Stop()
{
    m_taskCapacity.Close();
    m_taskCoordinator->Stop();
}

void TaskExecutor::HandlePluginRemoved(const worker::PluginRemoved& removed)
{
    const char* taskErrorMessage = "Plugin 实例已失效";
    switch (removed.reason) {
        case worker::PluginRemovalReason::kExplicitUnregister:
            taskErrorMessage = "Plugin 实例已注销";
            break;
        case worker::PluginRemovalReason::kLeaseExpired:
            taskErrorMessage = "Plugin 租约已过期";
            break;
        case worker::PluginRemovalReason::kHealthCheckFailed:
            taskErrorMessage = "Plugin 实例健康检查失败";
            break;
        case worker::PluginRemovalReason::kExecutionQueryFailed:
            taskErrorMessage = "Plugin 实例已失效";
            break;
        case worker::PluginRemovalReason::kWorkerStopping:
            taskErrorMessage = "Worker 正在停止";
            break;
    }
    m_taskCoordinator->FailBindingsForInstance(removed.instance.instanceId, taskErrorMessage);
}

TaskStartResult TaskExecutor::StartTask(const TaskStartCommand& command)
{
    return m_taskCoordinator->StartTask(command);
}

TaskQueryResult TaskExecutor::GetTask(const TaskQuery& query)
{
    return m_taskCoordinator->GetTask(query);
}

TaskCalculateResult TaskExecutor::CalculateTask(const TaskCalculateCommand& command)
{
    TaskCalculateResult result;
    const nlohmann::json payload = nlohmann::json::parse(command.payloadJson, nullptr, false);
    if (!IsValidRouteKey(command.routeKey) || payload.is_discarded() || !payload.is_object()) {
        result.status = {ResultCode::kInvalidArgument, "route_key 或 JSON payload 无效"};
        result.failureReason = WorkerExecutionFailureReason::kRejected;
        return result;
    }
    std::optional<ExecutionPermit> permit = m_taskCapacity.TryAcquire();
    if (!permit.has_value()) {
        result.status = {ResultCode::kUnavailable, "Worker 任务容量已满"};
        result.failureReason = WorkerExecutionFailureReason::kCapacityExhausted;
        return result;
    }
    if (!SelectExecutionTarget(command.routeKey).has_value()) {
        result.status = {ResultCode::kNotFound, "route_key 无可用 Plugin 实例"};
        result.failureReason = WorkerExecutionFailureReason::kRejected;
        return result;
    }
    const PluginCalculationResult plugin = m_pluginService.Calculate(command.routeKey, command.payloadJson);
    if (plugin.status == PluginRpcStatus::kTransportFailure) {
        result.status = {ResultCode::kUnavailable, "Plugin 同步执行 RPC 失败: " + plugin.errorMessage};
        result.failureReason = WorkerExecutionFailureReason::kRejected;
        return result;
    }
    if (plugin.status == PluginRpcStatus::kRejected) {
        result.status = {ResultCode::kUnavailable, plugin.errorMessage};
        result.failureReason = WorkerExecutionFailureReason::kRejected;
        return result;
    }
    result.status = {ResultCode::kOk, ""};
    result.resultJson = plugin.resultJson;
    result.failureReason = WorkerExecutionFailureReason::kNone;
    return result;
}

std::size_t TaskExecutor::ActiveTaskCount() const
{
    return m_taskCapacity.Capture().activeTasks;
}

std::size_t TaskExecutor::MaxTaskCount() const
{
    return m_taskCapacity.Capture().maxTasks;
}

LoadSnapshot TaskExecutor::CaptureLoadSnapshot() const
{
    return m_taskCapacity.Capture();
}

void TaskExecutor::SetTaskEventCallback(TaskCoordinator::EventCallback callback)
{
    m_taskCoordinator->SetEventCallback(std::move(callback));
}

void TaskExecutor::SetTaskLoadChangedCallback(std::function<void()> callback)
{
    if (!callback) {
        m_taskCapacity.SetChangedCallback({});
        return;
    }
    m_taskCapacity.SetChangedCallback(
        [callback = std::move(callback)](const LoadSnapshot& /*snapshot*/) { callback(); });
}

std::optional<PluginExecutionTarget> TaskExecutor::SelectExecutionTarget(const std::string& routeKey)
{
    const auto target = m_pluginService.Select(routeKey);
    if (!target.has_value()) {
        return std::nullopt;
    }
    return PluginExecutionTarget{routeKey, target->instanceId, target->rpcEndpoint};
}

ExecutionStartDispatchResult TaskExecutor::DispatchStartExecution(const PluginExecutionTarget& target,
                                                                  const std::string& jobId,
                                                                  const std::string& payloadJson)
{
    const worker::PluginTarget pluginTarget{target.instanceId, target.rpcEndpoint};
    const PluginStartResult result = m_pluginService.StartExecution(pluginTarget, jobId, payloadJson);
    if (!result.rpcSucceeded) {
        return {ExecutionStartDispatchStatus::kUncertain, result.rpcErrorMessage};
    }
    if (!result.accepted) {
        return {ExecutionStartDispatchStatus::kRejected, result.pluginErrorMessage};
    }
    return {ExecutionStartDispatchStatus::kAccepted, {}};
}

ExecutionQueryResult TaskExecutor::DispatchGetExecution(const PluginExecutionTarget& target, const std::string& jobId)
{
    const worker::PluginTarget pluginTarget{target.instanceId, target.rpcEndpoint};
    const PluginQueryResult plugin = m_pluginService.GetExecution(pluginTarget, jobId);
    ExecutionQueryResult result;
    if (!plugin.rpcSucceeded) {
        return result;
    }
    if (!plugin.found) {
        result.status = ExecutionQueryStatus::kNotFound;
        return result;
    }
    result.status = ExecutionQueryStatus::kFound;
    result.state = static_cast<TaskExecutionState>(plugin.state);
    result.progressPercent = plugin.progressPercent;
    result.result = plugin.resultJson;
    if (result.state == TaskExecutionState::kFailed) {
        result.errorMessage = plugin.errorMessage;
    }
    return result;
}

}  // namespace dcp
