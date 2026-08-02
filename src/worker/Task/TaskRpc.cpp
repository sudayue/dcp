/**
 * @file TaskRpc.cpp
 * @brief Master 到 Worker 的异步任务 RPC 适配层实现
 *
 * 本文件是 Worker Proto 与 Task 内部类型之间的唯一边界：请求拆解为内部命令，
 * 内部结果写回 Proto 响应。TaskService 不经手 protobuf。
 */

#include "TaskRpc.h"

#include <utility>

#include <brpc/closure_guard.h>

#include "Protocol/StructJson.h"
#include "Task/TaskService.h"

namespace dcp {
namespace {

/**
 * @brief 将 Worker 业务状态映射为结构化失败原因
 */
dcp::v1::WorkerFailureReason MapFailureReason(WorkerExecutionFailureReason reason)
{
    switch (reason) {
        case WorkerExecutionFailureReason::kNone:
            return dcp::v1::WORKER_FAILURE_REASON_UNSPECIFIED;
        case WorkerExecutionFailureReason::kCapacityExhausted:
            return dcp::v1::WORKER_FAILURE_REASON_CAPACITY_EXHAUSTED;
        case WorkerExecutionFailureReason::kInternal:
            return dcp::v1::WORKER_FAILURE_REASON_INTERNAL;
        case WorkerExecutionFailureReason::kRejected:
            return dcp::v1::WORKER_FAILURE_REASON_REJECTED;
    }
    return dcp::v1::WORKER_FAILURE_REASON_INTERNAL;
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

void WriteProtoStatus(const ResultStatus& status, dcp::v1::OperationStatus* out)
{
    out->set_code(MapToProtoOperationCode(status.code));
    out->set_message(status.message);
}

dcp::v1::WorkerFailureReason MapQueryFailureReason(ResultCode code)
{
    return code == ResultCode::kInternalError ? dcp::v1::WORKER_FAILURE_REASON_INTERNAL
                                              : dcp::v1::WORKER_FAILURE_REASON_REJECTED;
}

}  // namespace

TaskRpc::TaskRpc(TaskService* taskService, std::string workerInstanceId)
    : m_taskService(taskService), m_workerInstanceId(std::move(workerInstanceId))
{
}

void TaskRpc::SetReady(bool ready)
{
    m_ready.store(ready, std::memory_order_release);
}

void TaskRpc::StartTask(google::protobuf::RpcController* controller, const dcp::v1::StartTaskRequest* request,
                        dcp::v1::StartTaskResponse* response, google::protobuf::Closure* done)
{
    (void)controller;
    brpc::ClosureGuard doneGuard(done);
    if (m_taskService == nullptr || request == nullptr) {
        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_INTERNAL_ERROR);
        response->mutable_status()->set_message("TaskService 未初始化");
        response->set_failure_reason(dcp::v1::WORKER_FAILURE_REASON_INTERNAL);
        return;
    }
    if (!IsReady()) {
        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_UNAVAILABLE);
        response->mutable_status()->set_message("Worker 尚未就绪");
        response->set_failure_reason(dcp::v1::WORKER_FAILURE_REASON_REJECTED);
        return;
    }
    dcp::v1::WorkerFailureReason failureReason = dcp::v1::WORKER_FAILURE_REASON_UNSPECIFIED;
    if (!ValidateWorkerInstance(request->expected_worker_instance_id(), *response->mutable_status(), &failureReason)) {
        response->set_failure_reason(failureReason);
        return;
    }
    const TaskStartCommand command{request->job_id(), request->route_key(), request->payload_json()};
    const TaskStartResult result = m_taskService->StartTask(command);
    WriteProtoStatus(result.status, response->mutable_status());
    response->set_failure_reason(MapFailureReason(result.failureReason));
}

void TaskRpc::GetTask(google::protobuf::RpcController* controller, const dcp::v1::GetTaskRequest* request,
                      dcp::v1::GetTaskResponse* response, google::protobuf::Closure* done)
{
    (void)controller;
    brpc::ClosureGuard doneGuard(done);
    if (m_taskService == nullptr || request == nullptr) {
        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_INTERNAL_ERROR);
        response->mutable_status()->set_message("TaskService 未初始化");
        response->set_failure_reason(dcp::v1::WORKER_FAILURE_REASON_INTERNAL);
        return;
    }
    if (!IsReady()) {
        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_UNAVAILABLE);
        response->mutable_status()->set_message("Worker 尚未就绪");
        response->set_failure_reason(dcp::v1::WORKER_FAILURE_REASON_REJECTED);
        return;
    }
    dcp::v1::WorkerFailureReason failureReason = dcp::v1::WORKER_FAILURE_REASON_UNSPECIFIED;
    if (!ValidateWorkerInstance(request->expected_worker_instance_id(), *response->mutable_status(), &failureReason)) {
        response->set_failure_reason(failureReason);
        return;
    }
    const TaskQuery query{request->job_id()};
    const TaskQueryResult result = m_taskService->GetTask(query);
    WriteProtoStatus(result.status, response->mutable_status());
    response->set_failure_reason(result.status.code == ResultCode::kOk ? dcp::v1::WORKER_FAILURE_REASON_UNSPECIFIED
                                                                       : MapQueryFailureReason(result.status.code));
    if (result.status.code == ResultCode::kOk) {
        response->set_job_id(result.jobId);
        response->set_state(MapToProtoJobState(result.state));
        response->set_progress_percent(result.progressPercent);
        ParseJsonToStruct(result.resultJson, response->mutable_result());
        response->set_error_message(result.errorMessage);
    }
}

void TaskRpc::CalculateTask(google::protobuf::RpcController* controller, const dcp::v1::CalculateTaskRequest* request,
                            dcp::v1::CalculateTaskResponse* response, google::protobuf::Closure* done)
{
    (void)controller;
    brpc::ClosureGuard doneGuard(done);
    if (m_taskService == nullptr || request == nullptr) {
        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_INTERNAL_ERROR);
        response->mutable_status()->set_message("TaskService 未初始化");
        response->set_failure_reason(dcp::v1::WORKER_FAILURE_REASON_INTERNAL);
        return;
    }
    if (!IsReady()) {
        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_UNAVAILABLE);
        response->mutable_status()->set_message("Worker 尚未就绪");
        response->set_failure_reason(dcp::v1::WORKER_FAILURE_REASON_REJECTED);
        return;
    }
    dcp::v1::WorkerFailureReason failureReason = dcp::v1::WORKER_FAILURE_REASON_UNSPECIFIED;
    if (!ValidateWorkerInstance(request->expected_worker_instance_id(), *response->mutable_status(), &failureReason)) {
        response->set_failure_reason(failureReason);
        return;
    }
    const TaskCalculateCommand command{request->route_key(), request->payload_json()};
    const TaskCalculateResult result = m_taskService->Calculate(command);
    WriteProtoStatus(result.status, response->mutable_status());
    ParseJsonToStruct(result.resultJson, response->mutable_result());
    response->set_failure_reason(MapFailureReason(result.failureReason));
}

bool TaskRpc::ValidateWorkerInstance(const std::string& expectedWorkerInstanceId, dcp::v1::OperationStatus& status,
                                     dcp::v1::WorkerFailureReason* failureReason) const
{
    if (expectedWorkerInstanceId.empty()) {
        status.set_code(dcp::v1::OPERATION_CODE_INVALID_ARGUMENT);
        status.set_message("expected_worker_instance_id 不能为空");
        *failureReason = dcp::v1::WORKER_FAILURE_REASON_REJECTED;
        return false;
    }
    if (expectedWorkerInstanceId != m_workerInstanceId) {
        status.set_code(dcp::v1::OPERATION_CODE_UNAVAILABLE);
        status.set_message("Worker 实例已变更");
        *failureReason = dcp::v1::WORKER_FAILURE_REASON_INSTANCE_MISMATCH;
        return false;
    }
    return true;
}

}  // namespace dcp
