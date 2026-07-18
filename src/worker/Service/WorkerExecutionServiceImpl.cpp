/**
 * @file WorkerExecutionServiceImpl.cpp
 * @brief Master 到 Worker 的异步任务 RPC 适配层实现
 */

#include "WorkerExecutionServiceImpl.h"

#include <brpc/closure_guard.h>

#include "WorkerComponent.h"

namespace dcp {

WorkerExecutionServiceImpl::WorkerExecutionServiceImpl(WorkerComponent* workerComponent)
    : m_workerComponent(workerComponent)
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
    m_workerComponent->CalculateTask(*request, response);
}

}  // namespace dcp
