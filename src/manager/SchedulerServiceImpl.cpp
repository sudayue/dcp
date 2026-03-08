/**
 * @file SchedulerServiceImpl.cpp
 * @brief Manager 南向 RPC 服务实现（薄代理，转发至 ManagerService）
 */

#include "SchedulerServiceImpl.h"

#include "brpc/closure_guard.h"
#include "brpc/controller.h"

namespace dcp {

SchedulerServiceImpl::SchedulerServiceImpl() : m_managerService(nullptr) {}

SchedulerServiceImpl::SchedulerServiceImpl(ManagerService* managerService)
    : m_managerService(managerService) {}

SchedulerServiceImpl::~SchedulerServiceImpl() = default;

void SchedulerServiceImpl::SubmitJob(
    google::protobuf::RpcController* controller,
    const dcp::v1::SubmitJobRequest* request,
    dcp::v1::SubmitJobResponse* response,
    google::protobuf::Closure* done) {
    (void)controller;
    brpc::ClosureGuard doneGuard(done);
    if (!m_managerService) {
        response->set_code(500);
        response->set_message("Manager service not initialized");
        return;
    }
    m_managerService->SubmitJob(request->input_payload(), "", response);
}

void SchedulerServiceImpl::QueryJob(
    google::protobuf::RpcController* controller,
    const dcp::v1::QueryJobRequest* request,
    dcp::v1::QueryJobResponse* response,
    google::protobuf::Closure* done) {
    (void)controller;
    brpc::ClosureGuard doneGuard(done);
    if (!m_managerService) {
        response->set_code(500);
        response->set_message("Manager service not initialized");
        return;
    }
    m_managerService->QueryJob(request->job_id(), response);
}

void SchedulerServiceImpl::CancelJob(
    google::protobuf::RpcController* controller,
    const dcp::v1::CancelJobRequest* request,
    dcp::v1::CancelJobResponse* response,
    google::protobuf::Closure* done) {
    (void)controller;
    brpc::ClosureGuard doneGuard(done);
    if (!m_managerService) {
        response->set_code(500);
        response->set_message("Manager service not initialized");
        return;
    }
    m_managerService->CancelJob(request->job_id(), request->reason(), response);
}

void SchedulerServiceImpl::RegisterWorker(
    google::protobuf::RpcController* controller,
    const dcp::v1::RegisterWorkerRequest* request,
    dcp::v1::RegisterWorkerResponse* response,
    google::protobuf::Closure* done) {
    (void)controller;
    brpc::ClosureGuard doneGuard(done);
    if (!m_managerService) {
        response->set_code(500);
        response->set_message("Manager service not initialized");
        return;
    }
    m_managerService->RegisterWorker(*request, response);
}

void SchedulerServiceImpl::Heartbeat(
    google::protobuf::RpcController* controller,
    const dcp::v1::HeartbeatRequest* request,
    dcp::v1::HeartbeatResponse* response,
    google::protobuf::Closure* done) {
    (void)controller;
    brpc::ClosureGuard doneGuard(done);
    if (!m_managerService) {
        response->set_code(500);
        response->set_message("Manager service not initialized");
        return;
    }
    m_managerService->Heartbeat(*request, response);
}

void SchedulerServiceImpl::UnregisterWorker(
    google::protobuf::RpcController* controller,
    const dcp::v1::UnregisterWorkerRequest* request,
    dcp::v1::UnregisterWorkerResponse* response,
    google::protobuf::Closure* done) {
    (void)controller;
    brpc::ClosureGuard doneGuard(done);
    if (!m_managerService) {
        response->set_code(500);
        response->set_message("Manager service not initialized");
        return;
    }
    m_managerService->UnregisterWorker(*request, response);
}

void SchedulerServiceImpl::ReportResult(
    google::protobuf::RpcController* controller,
    const dcp::v1::ReportResultRequest* request,
    dcp::v1::ReportResultResponse* response,
    google::protobuf::Closure* done) {
    (void)controller;
    brpc::ClosureGuard doneGuard(done);
    if (!m_managerService) {
        response->set_code(500);
        response->set_message("Manager service not initialized");
        return;
    }
    m_managerService->ReportTaskResult(*request, response);
}

}  // namespace dcp
