/**
 * @file TaskExecutor.cpp
 * @brief Worker Task 业务执行入口实现
 */

#include "TaskExecutor.h"

#include <optional>
#include <utility>

#include <nlohmann/json.hpp>

#include "Protocol/ProtocolValidation.h"
#include "Protocol/StructJson.h"

namespace dcp {
namespace {

/**
 * @brief 将内部 ResultCode 映射回协议层 OperationCode
 */
dcp::v1::OperationCode MapToProtoOperationCode(ResultCode code)
{
    switch (code) {
        case ResultCode::kOk:
            return dcp::v1::OPERATION_CODE_OK;
        case ResultCode::kInvalidArgument:
            return dcp::v1::OPERATION_CODE_INVALID_ARGUMENT;
        case ResultCode::kNotFound:
            return dcp::v1::OPERATION_CODE_NOT_FOUND;
        case ResultCode::kAlreadyExists:
            return dcp::v1::OPERATION_CODE_ALREADY_EXISTS;
        case ResultCode::kUnavailable:
            return dcp::v1::OPERATION_CODE_UNAVAILABLE;
        case ResultCode::kTimeout:
            return dcp::v1::OPERATION_CODE_TIMEOUT;
        case ResultCode::kInternalError:
            return dcp::v1::OPERATION_CODE_INTERNAL_ERROR;
        case ResultCode::kNotSupported:
            return dcp::v1::OPERATION_CODE_NOT_SUPPORTED;
    }
    return dcp::v1::OPERATION_CODE_INTERNAL_ERROR;
}

/**
 * @brief 将内部 TaskExecutionState 映射回 Plugin 协议 ExecutionState
 *
 * B02 过渡期：ExecutionQueryResult 仍持有 Plugin Proto 枚举，B01 内部化后此映射删除。
 */
dcp::plugin::v1::ExecutionState MapToProtoExecutionState(TaskExecutionState state)
{
    switch (state) {
        case TaskExecutionState::kPending:
            return dcp::plugin::v1::EXECUTION_STATE_PENDING;
        case TaskExecutionState::kRunning:
            return dcp::plugin::v1::EXECUTION_STATE_RUNNING;
        case TaskExecutionState::kSucceeded:
            return dcp::plugin::v1::EXECUTION_STATE_SUCCEEDED;
        case TaskExecutionState::kFailed:
            return dcp::plugin::v1::EXECUTION_STATE_FAILED;
        case TaskExecutionState::kUnspecified:
        default:
            return dcp::plugin::v1::EXECUTION_STATE_UNSPECIFIED;
    }
}

void WriteProtoStatus(const ResultStatus& status, dcp::v1::OperationStatus* out)
{
    out->set_code(MapToProtoOperationCode(status.code));
    out->set_message(status.message);
}

}  // namespace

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

WorkerExecutionFailureReason TaskExecutor::StartTask(const dcp::v1::StartTaskRequest& request,
                                                     dcp::v1::StartTaskResponse* response)
{
    return m_taskCoordinator->StartTask(request, response);
}

WorkerExecutionFailureReason TaskExecutor::GetTask(const dcp::v1::GetTaskRequest& request,
                                                   dcp::v1::GetTaskResponse* response)
{
    m_taskCoordinator->GetTask(request, response);
    return response->status().code() == dcp::v1::OPERATION_CODE_OK ? WorkerExecutionFailureReason::kNone
                                                                   : WorkerExecutionFailureReason::kRejected;
}

WorkerExecutionFailureReason TaskExecutor::CalculateTask(const dcp::v1::CalculateTaskRequest& request,
                                                         dcp::v1::CalculateTaskResponse* response)
{
    const nlohmann::json payload = nlohmann::json::parse(request.payload_json(), nullptr, false);
    if (!IsValidRouteKey(request.route_key()) || payload.is_discarded() || !payload.is_object()) {
        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_INVALID_ARGUMENT);
        response->mutable_status()->set_message("route_key 或 JSON payload 无效");
        return WorkerExecutionFailureReason::kRejected;
    }
    std::optional<ExecutionPermit> permit = m_taskCapacity.TryAcquire();
    if (!permit.has_value()) {
        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_UNAVAILABLE);
        response->mutable_status()->set_message("Worker 任务容量已满");
        return WorkerExecutionFailureReason::kCapacityExhausted;
    }
    const PluginCalculationResult result = m_pluginManager.Calculate(request.route_key(), request.payload_json());
    if (result.status == PluginInvocationStatus::kTransportFailure) {
        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_UNAVAILABLE);
        response->mutable_status()->set_message("Plugin 同步执行 RPC 失败: " + result.pluginStatus.message);
        return WorkerExecutionFailureReason::kRejected;
    }
    WriteProtoStatus(result.pluginStatus, response->mutable_status());
    ParseJsonToStruct(result.resultJson, response->mutable_result());
    return result.status == PluginInvocationStatus::kSucceeded ? WorkerExecutionFailureReason::kNone
                                                               : WorkerExecutionFailureReason::kRejected;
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
    result.state = MapToProtoExecutionState(plugin.state);
    result.progressPercent = plugin.progressPercent;
    ParseJsonToStruct(plugin.resultJson, &result.result);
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
