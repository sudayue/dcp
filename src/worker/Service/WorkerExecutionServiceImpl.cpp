/**
 * @file WorkerExecutionServiceImpl.cpp
 * @brief Master 到 Worker 的异步任务 RPC 适配层实现
 */

#include "WorkerExecutionServiceImpl.h"

#include <utility>

#include <brpc/closure_guard.h>

#include "WorkerComponent.h"

namespace dcp {
namespace {

/**
 * @brief 将 Worker 业务状态映射为结构化失败原因
 * @param status WorkerComponent 返回的业务状态
 * @return 协议层失败原因；成功状态返回未指定
 */
dcp::v1::WorkerFailureReason MapFailureReason(const dcp::v1::OperationStatus& status)
{
    if (status.code() == dcp::v1::OPERATION_CODE_OK) {
        return dcp::v1::WORKER_FAILURE_REASON_UNSPECIFIED;
    }
    if (status.code() == dcp::v1::OPERATION_CODE_INTERNAL_ERROR) {
        return dcp::v1::WORKER_FAILURE_REASON_INTERNAL;
    }
    if (status.code() == dcp::v1::OPERATION_CODE_UNAVAILABLE && status.message() == "Worker 任务容量已满") {
        return dcp::v1::WORKER_FAILURE_REASON_CAPACITY_EXHAUSTED;
    }
    return dcp::v1::WORKER_FAILURE_REASON_REJECTED;
}

}  // namespace

WorkerExecutionServiceImpl::WorkerExecutionServiceImpl(WorkerComponent* workerComponent, std::string workerInstanceId)
    : m_workerComponent(workerComponent), m_workerInstanceId(std::move(workerInstanceId))
{
}

void WorkerExecutionServiceImpl::StartTask(google::protobuf::RpcController* controller,
                                           const dcp::v1::StartTaskRequest* request,
                                           dcp::v1::StartTaskResponse* response, google::protobuf::Closure* done)
{
    (void)controller;
    brpc::ClosureGuard doneGuard(done);
    if (m_workerComponent == nullptr || request == nullptr) {
        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_INTERNAL_ERROR);
        response->mutable_status()->set_message("WorkerComponent 未初始化");
        response->set_failure_reason(dcp::v1::WORKER_FAILURE_REASON_INTERNAL);
        return;
    }
    dcp::v1::WorkerFailureReason failureReason = dcp::v1::WORKER_FAILURE_REASON_UNSPECIFIED;
    if (!ValidateWorkerInstance(request->expected_worker_instance_id(), *response->mutable_status(), &failureReason)) {
        response->set_failure_reason(failureReason);
        return;
    }
    m_workerComponent->StartTask(*request, response);
    response->set_failure_reason(MapFailureReason(response->status()));
}

void WorkerExecutionServiceImpl::GetTask(google::protobuf::RpcController* controller,
                                         const dcp::v1::GetTaskRequest* request, dcp::v1::GetTaskResponse* response,
                                         google::protobuf::Closure* done)
{
    (void)controller;
    brpc::ClosureGuard doneGuard(done);
    if (m_workerComponent == nullptr || request == nullptr) {
        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_INTERNAL_ERROR);
        response->mutable_status()->set_message("WorkerComponent 未初始化");
        response->set_failure_reason(dcp::v1::WORKER_FAILURE_REASON_INTERNAL);
        return;
    }
    dcp::v1::WorkerFailureReason failureReason = dcp::v1::WORKER_FAILURE_REASON_UNSPECIFIED;
    if (!ValidateWorkerInstance(request->expected_worker_instance_id(), *response->mutable_status(), &failureReason)) {
        response->set_failure_reason(failureReason);
        return;
    }
    m_workerComponent->GetTask(*request, response);
    response->set_failure_reason(MapFailureReason(response->status()));
}

void WorkerExecutionServiceImpl::CalculateTask(google::protobuf::RpcController* controller,
                                               const dcp::v1::CalculateTaskRequest* request,
                                               dcp::v1::CalculateTaskResponse* response,
                                               google::protobuf::Closure* done)
{
    (void)controller;
    brpc::ClosureGuard doneGuard(done);
    if (m_workerComponent == nullptr || request == nullptr) {
        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_INTERNAL_ERROR);
        response->mutable_status()->set_message("WorkerComponent 未初始化");
        response->set_failure_reason(dcp::v1::WORKER_FAILURE_REASON_INTERNAL);
        return;
    }
    dcp::v1::WorkerFailureReason failureReason = dcp::v1::WORKER_FAILURE_REASON_UNSPECIFIED;
    if (!ValidateWorkerInstance(request->expected_worker_instance_id(), *response->mutable_status(), &failureReason)) {
        response->set_failure_reason(failureReason);
        return;
    }
    m_workerComponent->CalculateTask(*request, response);
    response->set_failure_reason(MapFailureReason(response->status()));
}

bool WorkerExecutionServiceImpl::ValidateWorkerInstance(const std::string& expectedWorkerInstanceId,
                                                        dcp::v1::OperationStatus& status,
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
