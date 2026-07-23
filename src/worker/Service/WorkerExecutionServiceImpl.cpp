/**
 * @file WorkerExecutionServiceImpl.cpp
 * @brief Master 到 Worker 的异步任务 RPC 适配层实现
 */

#include "WorkerExecutionServiceImpl.h"

#include <utility>

#include <brpc/closure_guard.h>

#include "WorkerComponent.h"

namespace dcp {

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
        return;
    }
    if (!ValidateWorkerInstance(request->expected_worker_instance_id(), *response->mutable_status())) {
        return;
    }
    m_workerComponent->StartTask(*request, response);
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
        return;
    }
    if (!ValidateWorkerInstance(request->expected_worker_instance_id(), *response->mutable_status())) {
        return;
    }
    m_workerComponent->GetTask(*request, response);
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
        return;
    }
    if (!ValidateWorkerInstance(request->expected_worker_instance_id(), *response->mutable_status())) {
        return;
    }
    m_workerComponent->CalculateTask(*request, response);
}

bool WorkerExecutionServiceImpl::ValidateWorkerInstance(const std::string& expectedWorkerInstanceId,
                                                        dcp::v1::OperationStatus& status) const
{
    if (expectedWorkerInstanceId.empty()) {
        status.set_code(dcp::v1::OPERATION_CODE_INVALID_ARGUMENT);
        status.set_message("expected_worker_instance_id 不能为空");
        return false;
    }
    if (expectedWorkerInstanceId != m_workerInstanceId) {
        status.set_code(dcp::v1::OPERATION_CODE_UNAVAILABLE);
        status.set_message("Worker 实例已变更");
        return false;
    }
    return true;
}

}  // namespace dcp
