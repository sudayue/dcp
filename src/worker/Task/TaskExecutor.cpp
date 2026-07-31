/**
 * @file TaskExecutor.cpp
 * @brief Worker Task 业务执行入口实现
 */

#include "TaskExecutor.h"

#include <optional>
#include <utility>

#include <nlohmann/json.hpp>

#include "Plugin/PluginManager.h"
#include "Protocol/ProtocolValidation.h"

namespace dcp {

TaskExecutor::TaskExecutor(PluginManager& pluginManager, TaskExecutorOptions options)
    : m_pluginManager(pluginManager), m_taskCapacity(options.maxTasks)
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
        m_pluginManager.Evict(target.routeKey, target.instanceId, "异步执行查询连续失败");
    });
    m_pluginManager.SetInstanceRemovedCallback([this](const PluginRemovedEvent& event) { HandlePluginRemoved(event); });
}

TaskExecutor::~TaskExecutor()
{
    Stop();
    m_pluginManager.ClearInstanceRemovedCallbackAndWait();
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

void TaskExecutor::HandlePluginRemoved(const PluginRemovedEvent& event)
{
    const char* taskErrorMessage = "Plugin 实例已失效";
    switch (event.reason) {
        case PluginRemovalReason::kExplicitUnregister:
            taskErrorMessage = "Plugin 实例已注销";
            break;
        case PluginRemovalReason::kLeaseExpired:
            taskErrorMessage = "Plugin 租约已过期";
            break;
        case PluginRemovalReason::kHealthCheckFailed:
            taskErrorMessage = "Plugin 实例健康检查失败";
            break;
        case PluginRemovalReason::kExecutionQueryFailed:
            taskErrorMessage = "Plugin 实例已失效";
            break;
    }
    m_taskCoordinator->FailBindingsForInstance(event.route.instanceId, taskErrorMessage);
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
    const PluginCalculationResult plugin = m_pluginManager.Calculate(command.routeKey, command.payloadJson);
    if (plugin.status == PluginInvocationStatus::kTransportFailure) {
        result.status = {ResultCode::kUnavailable, "Plugin 同步执行 RPC 失败: " + plugin.pluginStatus.message};
        result.failureReason = WorkerExecutionFailureReason::kRejected;
        return result;
    }
    result.status = plugin.pluginStatus;
    result.resultJson = plugin.resultJson;
    result.failureReason = plugin.status == PluginInvocationStatus::kSucceeded
                               ? WorkerExecutionFailureReason::kNone
                               : WorkerExecutionFailureReason::kRejected;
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
    const auto route = m_pluginManager.SelectRoute(routeKey);
    if (!route.has_value()) {
        return std::nullopt;
    }
    return PluginExecutionTarget{route->routeKey, route->instanceId, route->advertisedEndpoint};
}

ExecutionStartDispatchResult TaskExecutor::DispatchStartExecution(const PluginExecutionTarget& target,
                                                                  const std::string& jobId,
                                                                  const std::string& payloadJson)
{
    const PluginStartResult result = m_pluginManager.StartExecution(ToPluginRoute(target), jobId, payloadJson);
    if (!result.rpcSucceeded) {
        return {ExecutionStartDispatchStatus::kUncertain, result.rpcErrorMessage};
    }
    if (result.status.code != ResultCode::kOk) {
        return {ExecutionStartDispatchStatus::kRejected, result.status.message};
    }
    return {ExecutionStartDispatchStatus::kAccepted, result.status.message};
}

ExecutionQueryResult TaskExecutor::DispatchGetExecution(const PluginExecutionTarget& target, const std::string& jobId)
{
    const PluginQueryResult plugin = m_pluginManager.GetExecution(ToPluginRoute(target), jobId);
    ExecutionQueryResult result;
    if (!plugin.rpcSucceeded) {
        return result;
    }
    if (plugin.status.code == ResultCode::kNotFound) {
        result.status = ExecutionQueryStatus::kNotFound;
        return result;
    }
    if (plugin.status.code != ResultCode::kOk) {
        return result;
    }
    result.status = ExecutionQueryStatus::kFound;
    result.state = plugin.state;
    result.progressPercent = plugin.progressPercent;
    result.result = plugin.resultJson;
    if (plugin.state == TaskExecutionState::kFailed) {
        result.errorMessage = plugin.status.message;
    }
    return result;
}

PluginRoute TaskExecutor::ToPluginRoute(const PluginExecutionTarget& target)
{
    PluginRoute route;
    route.routeKey = target.routeKey;
    route.instanceId = target.instanceId;
    route.advertisedEndpoint = target.rpcEndpoint;
    return route;
}

}  // namespace dcp
