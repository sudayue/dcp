/**
 * @file WorkerRouter.cpp
 * @brief Master 侧 Worker 路由选择与固定目标调用实现
 */

#include "WorkerRouter.h"

#include <nlohmann/json.hpp>

#include "Protocol/ProtocolValidation.h"
#include "WorkerSessionInvalidator.h"

namespace dcp {

WorkerRouter::WorkerRouter(WorkerDirectory& workerDirectory, WorkerExecutionPort& executionPort)
    : m_workerDirectory(workerDirectory), m_executionPort(executionPort)
{
}

WorkerRouter::WorkerRouter(WorkerDirectory& workerDirectory, WorkerExecutionPort& executionPort,
                           WorkerSessionInvalidator& sessionInvalidator)
    : m_workerDirectory(workerDirectory), m_executionPort(executionPort), m_sessionInvalidator(&sessionInvalidator)
{
}

WorkerRouteSelectionResult WorkerRouter::ResolveRoute(const std::string& routeKey)
{
    return m_workerDirectory.SelectRouteForTask(routeKey);
}

RouteCalculationResult WorkerRouter::Calculate(const std::string& routeKey, const std::string& payloadJson)
{
    const nlohmann::json payload = nlohmann::json::parse(payloadJson, nullptr, false);
    if (!IsValidRouteKey(routeKey) || payload.is_discarded() || !payload.is_object()) {
        return {dcp::v1::OPERATION_CODE_INVALID_ARGUMENT, "route_key 或 JSON payload 无效", {}};
    }

    const WorkerRouteSelectionResult selection = ResolveRoute(routeKey);
    if (!selection.target.has_value()) {
        const bool routeNotFound = selection.status == WorkerRouteSelectionStatus::kNotFound;
        return {routeNotFound ? dcp::v1::OPERATION_CODE_NOT_FOUND : dcp::v1::OPERATION_CODE_UNAVAILABLE,
                routeNotFound ? "route_key 没有可用 Worker" : "支持 route_key 的 Worker 均已满载",
                {}};
    }

    RouteCalculationDispatchResult result =
        m_executionPort.CalculateTask(CalculateTaskCommand{*selection.target, routeKey, payloadJson});
    InvalidateOnInstanceMismatch(result.failureReason, *selection.target);
    return result;
}

RouteJobDispatchResult WorkerRouter::StartTask(const WorkerDispatchTarget& target, const std::string& jobId,
                                               const std::string& routeKey, const std::string& payloadJson)
{
    if (!IsWorkerAvailable(target)) {
        return {dcp::v1::OPERATION_CODE_UNAVAILABLE, "绑定 Worker 已失效或快照过期"};
    }
    RouteJobDispatchResult result = m_executionPort.StartTask(StartTaskCommand{target, jobId, routeKey, payloadJson});
    InvalidateOnInstanceMismatch(result.failureReason, target);
    return result;
}

RefreshTaskResult WorkerRouter::GetTask(const WorkerDispatchTarget& target, const std::string& jobId)
{
    if (!IsWorkerAvailable(target)) {
        RefreshTaskResult result;
        result.code = dcp::v1::OPERATION_CODE_UNAVAILABLE;
        result.message = "绑定 Worker 已失效或快照过期";
        result.failureReason = WorkerCallFailureReason::kUnavailable;
        return result;
    }
    RefreshTaskResult result = m_executionPort.GetTask(GetTaskCommand{target, jobId});
    InvalidateOnInstanceMismatch(result.failureReason, target);
    return result;
}

bool WorkerRouter::IsWorkerAvailable(const WorkerDispatchTarget& target) const
{
    return m_workerDirectory.IsWorkerAvailable(target.endpoint, target.workerInstanceId);
}

void WorkerRouter::InvalidateOnInstanceMismatch(WorkerCallFailureReason failureReason,
                                                const WorkerDispatchTarget& target)
{
    if (failureReason == WorkerCallFailureReason::kInstanceMismatch && m_sessionInvalidator != nullptr) {
        m_sessionInvalidator->Invalidate(target, "Worker 实例已变更");
    }
}

}  // namespace dcp
