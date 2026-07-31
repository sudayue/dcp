/**
 * @file TaskService.cpp
 * @brief Master 到 Worker 的异步任务 RPC 适配层实现
 */

#include "TaskService.h"

#include <utility>

#include <brpc/closure_guard.h>

#include "Task/TaskExecutor.h"

namespace dcp {
namespace {

/**
 * @brief 将 Worker 业务状态映射为结构化失败原因
 * @param reason TaskExecutor 返回的类型化失败原因
 * @return 协议层失败原因；成功状态返回未指定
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

}  // namespace

TaskService::TaskService(TaskExecutor* taskExecutor, std::string workerInstanceId)
    : m_taskExecutor(taskExecutor), m_workerInstanceId(std::move(workerInstanceId))
{
}

void TaskService::SetReady(bool ready)
{
    m_ready.store(ready, std::memory_order_release);
}

void TaskService::StartTask(google::protobuf::RpcController* controller, const dcp::v1::StartTaskRequest* request,
                            dcp::v1::StartTaskResponse* response, google::protobuf::Closure* done)
{
    (void)controller;
    brpc::ClosureGuard doneGuard(done);
    if (m_taskExecutor == nullptr || request == nullptr) {
        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_INTERNAL_ERROR);
        response->mutable_status()->set_message("TaskExecutor 未初始化");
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
    response->set_failure_reason(MapFailureReason(m_taskExecutor->StartTask(*request, response)));
}

void TaskService::GetTask(google::protobuf::RpcController* controller, const dcp::v1::GetTaskRequest* request,
                          dcp::v1::GetTaskResponse* response, google::protobuf::Closure* done)
{
    (void)controller;
    brpc::ClosureGuard doneGuard(done);
    if (m_taskExecutor == nullptr || request == nullptr) {
        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_INTERNAL_ERROR);
        response->mutable_status()->set_message("TaskExecutor 未初始化");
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
    response->set_failure_reason(MapFailureReason(m_taskExecutor->GetTask(*request, response)));
}

void TaskService::CalculateTask(google::protobuf::RpcController* controller,
                                const dcp::v1::CalculateTaskRequest* request, dcp::v1::CalculateTaskResponse* response,
                                google::protobuf::Closure* done)
{
    (void)controller;
    brpc::ClosureGuard doneGuard(done);
    if (m_taskExecutor == nullptr || request == nullptr) {
        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_INTERNAL_ERROR);
        response->mutable_status()->set_message("TaskExecutor 未初始化");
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
    response->set_failure_reason(MapFailureReason(m_taskExecutor->CalculateTask(*request, response)));
}

bool TaskService::ValidateWorkerInstance(const std::string& expectedWorkerInstanceId, dcp::v1::OperationStatus& status,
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
