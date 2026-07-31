/**
 * @file StandaloneWorkerExecution.cpp
 * @brief Standalone 进程内 Worker 执行 Adapter 实现
 */

#include "StandaloneWorkerExecution.h"

#include "Task/TaskExecutor.h"
#include "worker_execution.pb.h"

namespace dcp {
namespace {

WorkerCallFailureReason MapTaskFailureReason(WorkerExecutionFailureReason reason)
{
    switch (reason) {
        case WorkerExecutionFailureReason::kNone:
            return WorkerCallFailureReason::kNone;
        case WorkerExecutionFailureReason::kCapacityExhausted:
            return WorkerCallFailureReason::kCapacityExhausted;
        case WorkerExecutionFailureReason::kRejected:
            return WorkerCallFailureReason::kWorkerRejected;
        case WorkerExecutionFailureReason::kInternal:
            return WorkerCallFailureReason::kInternal;
    }
    return WorkerCallFailureReason::kInternal;
}

}  // namespace

StandaloneWorkerExecution::StandaloneWorkerExecution(TaskExecutor& taskExecutor) : m_taskExecutor(taskExecutor) {}

RouteJobDispatchResult StandaloneWorkerExecution::StartTask(const StartTaskCommand& command)
{
    dcp::v1::StartTaskRequest request;
    request.set_job_id(command.jobId);
    request.set_route_key(command.routeKey);
    request.set_payload_json(command.payloadJson);
    dcp::v1::StartTaskResponse response;
    const WorkerExecutionFailureReason failureReason = m_taskExecutor.StartTask(request, &response);
    return {response.status().code(), response.status().message(), MapTaskFailureReason(failureReason)};
}

RouteCalculationDispatchResult StandaloneWorkerExecution::CalculateTask(const CalculateTaskCommand& command)
{
    dcp::v1::CalculateTaskRequest request;
    request.set_route_key(command.routeKey);
    request.set_payload_json(command.payloadJson);
    dcp::v1::CalculateTaskResponse response;
    const WorkerExecutionFailureReason failureReason = m_taskExecutor.CalculateTask(request, &response);

    RouteCalculationDispatchResult result;
    result.code = response.status().code();
    result.message = response.status().message();
    result.result.CopyFrom(response.result());
    result.failureReason = MapTaskFailureReason(failureReason);
    return result;
}

RefreshTaskResult StandaloneWorkerExecution::GetTask(const GetTaskCommand& command)
{
    dcp::v1::GetTaskRequest request;
    request.set_job_id(command.jobId);
    dcp::v1::GetTaskResponse response;
    const WorkerExecutionFailureReason failureReason = m_taskExecutor.GetTask(request, &response);

    RefreshTaskResult result;
    result.code = response.status().code();
    result.message = response.status().message();
    result.failureReason = MapTaskFailureReason(failureReason);
    if (result.code != dcp::v1::OPERATION_CODE_OK || response.job_id() != command.jobId ||
        response.state() == dcp::v1::JOB_STATE_UNSPECIFIED || response.progress_percent() > 100) {
        return result;
    }
    result.fetched = true;
    result.state = response.state();
    result.progressPercent = response.progress_percent();
    result.result.CopyFrom(response.result());
    result.errorMessage = response.error_message();
    return result;
}

}  // namespace dcp
