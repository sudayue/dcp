/**
 * @file StandaloneWorkerExecution.cpp
 * @brief Standalone 进程内 Worker 执行 Adapter 实现
 */

#include "StandaloneWorkerExecution.h"

#include "Protocol/StructJson.h"
#include "Task/TaskExecutor.h"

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

/**
 * @brief 将内部 ResultCode 映射为协议层 OperationCode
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
 * @brief 将内部 TaskExecutionState 映射为协议层 JobState
 */
dcp::v1::JobState MapToProtoJobState(TaskExecutionState state)
{
    switch (state) {
        case TaskExecutionState::kPending:
            return dcp::v1::JOB_STATE_PENDING;
        case TaskExecutionState::kRunning:
            return dcp::v1::JOB_STATE_RUNNING;
        case TaskExecutionState::kSucceeded:
            return dcp::v1::JOB_STATE_SUCCEEDED;
        case TaskExecutionState::kFailed:
            return dcp::v1::JOB_STATE_FAILED;
        case TaskExecutionState::kUnspecified:
        default:
            return dcp::v1::JOB_STATE_UNSPECIFIED;
    }
}

}  // namespace

StandaloneWorkerExecution::StandaloneWorkerExecution(TaskExecutor& taskExecutor) : m_taskExecutor(taskExecutor) {}

RouteJobDispatchResult StandaloneWorkerExecution::StartTask(const StartTaskCommand& command)
{
    const TaskStartCommand taskCommand{command.jobId, command.routeKey, command.payloadJson};
    const TaskStartResult result = m_taskExecutor.StartTask(taskCommand);
    return {MapToProtoOperationCode(result.status.code), result.status.message,
            MapTaskFailureReason(result.failureReason)};
}

RouteCalculationDispatchResult StandaloneWorkerExecution::CalculateTask(const CalculateTaskCommand& command)
{
    const TaskCalculateCommand taskCommand{command.routeKey, command.payloadJson};
    const TaskCalculateResult result = m_taskExecutor.CalculateTask(taskCommand);

    RouteCalculationDispatchResult dispatch;
    dispatch.code = MapToProtoOperationCode(result.status.code);
    dispatch.message = result.status.message;
    ParseJsonToStruct(result.resultJson, &dispatch.result);
    dispatch.failureReason = MapTaskFailureReason(result.failureReason);
    return dispatch;
}

RefreshTaskResult StandaloneWorkerExecution::GetTask(const GetTaskCommand& command)
{
    const TaskQuery query{command.jobId};
    const TaskQueryResult result = m_taskExecutor.GetTask(query);

    RefreshTaskResult refresh;
    refresh.code = MapToProtoOperationCode(result.status.code);
    refresh.message = result.status.message;
    refresh.failureReason = result.status.code == ResultCode::kOk ? WorkerCallFailureReason::kNone
                                                                  : WorkerCallFailureReason::kWorkerRejected;
    if (refresh.code != dcp::v1::OPERATION_CODE_OK || result.jobId != command.jobId ||
        MapToProtoJobState(result.state) == dcp::v1::JOB_STATE_UNSPECIFIED || result.progressPercent > 100) {
        return refresh;
    }
    refresh.fetched = true;
    refresh.state = MapToProtoJobState(result.state);
    refresh.progressPercent = result.progressPercent;
    ParseJsonToStruct(result.resultJson, &refresh.result);
    refresh.errorMessage = result.errorMessage;
    return refresh;
}

}  // namespace dcp
