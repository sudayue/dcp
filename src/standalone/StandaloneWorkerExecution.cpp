/**
 * @file StandaloneWorkerExecution.cpp
 * @brief Standalone 进程内 Worker 执行 Adapter 实现
 */

#include "StandaloneWorkerExecution.h"

#include "WorkerComponent.h"
#include "worker_execution.pb.h"

namespace dcp {

StandaloneWorkerExecution::StandaloneWorkerExecution(WorkerComponent& workerComponent)
    : m_workerComponent(workerComponent)
{
}

RouteJobDispatchResult StandaloneWorkerExecution::StartTask(const StartTaskCommand& command)
{
    dcp::v1::StartTaskRequest request;
    request.set_job_id(command.jobId);
    request.set_route_key(command.routeKey);
    request.set_payload_json(command.payloadJson);
    dcp::v1::StartTaskResponse response;
    m_workerComponent.StartTask(request, &response);
    return {response.status().code(), response.status().message(),
            MapWorkerCallFailureReason(response.failure_reason(), response.status().code())};
}

RouteCalculationDispatchResult StandaloneWorkerExecution::CalculateTask(const CalculateTaskCommand& command)
{
    dcp::v1::CalculateTaskRequest request;
    request.set_route_key(command.routeKey);
    request.set_payload_json(command.payloadJson);
    dcp::v1::CalculateTaskResponse response;
    m_workerComponent.CalculateTask(request, &response);

    RouteCalculationDispatchResult result;
    result.code = response.status().code();
    result.message = response.status().message();
    result.result.CopyFrom(response.result());
    result.failureReason = MapWorkerCallFailureReason(response.failure_reason(), response.status().code());
    return result;
}

RefreshTaskResult StandaloneWorkerExecution::GetTask(const GetTaskCommand& command)
{
    (void)command;
    return {};
}

}  // namespace dcp
