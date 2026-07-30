#include "WorkerControlGateway.h"

#include <utility>

#include <brpc/closure_guard.h>

#include "Identity/Uuid.h"
#include "Job/JobManager.h"
#include "Log/Log.h"
#include "Worker/WorkerDirectory.h"
#include "Worker/WorkerSessionInvalidator.h"

namespace dcp {
namespace {

enum class ErrorCode
{
    kOk = 0,
    kInvalidArgument = 1001,
    kNotFound = 1002,
    kAlreadyExists = 1003,
};

template <typename TResponse>
void WriteResponse(TResponse* response, ErrorCode code, const std::string& message)
{
    response->set_code(static_cast<int>(code));
    response->set_message(message);
}

void WriteOperationStatus(dcp::v1::OperationCode code, const std::string& message, dcp::v1::OperationStatus* status)
{
    status->set_code(code);
    status->set_message(message);
}

}  // namespace

WorkerControlGateway::WorkerControlGateway(WorkerDirectory* workerDirectory, JobManager* jobManager,
                                           WorkerSessionInvalidator* sessionInvalidator)
    : m_workerDirectory(workerDirectory),
      m_jobManager(jobManager),
      m_sessionInvalidator(sessionInvalidator),
      m_masterEpoch(GenerateUuidV4())
{
}

void WorkerControlGateway::RegisterWorker(const dcp::v1::RegisterWorkerRequest& request,
                                          dcp::v1::RegisterWorkerResponse* response)
{
    if (request.endpoint().empty() || request.worker_instance_id().empty()) {
        WriteResponse(response, ErrorCode::kInvalidArgument, "缺少 Worker endpoint 或 instance_id");
        return;
    }

    const WorkerRegisterMode registerMode =
        request.only_if_absent() ? WorkerRegisterMode::kOnlyIfAbsent : WorkerRegisterMode::kReplaceExisting;
    const WorkerRegisterResult registerResult =
        m_workerDirectory->RegisterWorker(request.endpoint(), request.worker_instance_id(), registerMode);
    if (!registerResult.accepted) {
        if (registerResult.status == WorkerRegisterStatus::kEndpointOccupied) {
            response->set_disposition(dcp::v1::REGISTER_WORKER_DISPOSITION_ENDPOINT_OCCUPIED);
            WriteResponse(response, ErrorCode::kAlreadyExists, "Worker endpoint 已由其他实例占用");
            return;
        }
        WriteResponse(response, ErrorCode::kInvalidArgument, "Worker 会话登记失败");
        return;
    }
    if (registerResult.replacedSession.has_value()) {
        if (m_sessionInvalidator != nullptr) {
            m_sessionInvalidator->Invalidate(
                {registerResult.replacedSession->endpoint, registerResult.replacedSession->instanceId},
                "Worker 实例已替换");
        } else if (m_jobManager != nullptr) {
            m_jobManager->FailJobsForWorker(registerResult.replacedSession->endpoint,
                                            registerResult.replacedSession->instanceId, "Worker 实例已替换");
        }
    }

    response->set_code(0);
    response->set_message("ok");
    response->set_detected_endpoint(request.endpoint());
    response->set_master_epoch(m_masterEpoch);
    response->set_disposition(dcp::v1::REGISTER_WORKER_DISPOSITION_ACCEPTED);
}

void WorkerControlGateway::UnregisterWorker(const dcp::v1::UnregisterWorkerRequest& request,
                                            dcp::v1::UnregisterWorkerResponse* response)
{
    if (request.endpoint().empty() || request.worker_instance_id().empty()) {
        WriteResponse(response, ErrorCode::kInvalidArgument, "缺少 Worker endpoint 或 instance_id");
        return;
    }

    const WorkerDispatchTarget target{request.endpoint(), request.worker_instance_id()};
    const bool removed = m_sessionInvalidator != nullptr
                             ? m_sessionInvalidator->Invalidate(target, "Worker 已注销")
                             : m_workerDirectory->UnregisterWorker(request.endpoint(), request.worker_instance_id());
    if (!removed) {
        WriteResponse(response, ErrorCode::kNotFound, "Worker 不存在或实例不匹配");
        return;
    }
    if (m_sessionInvalidator == nullptr && m_jobManager != nullptr) {
        m_jobManager->FailJobsForWorker(request.endpoint(), request.worker_instance_id(), "Worker 已注销");
    }
    WriteResponse(response, ErrorCode::kOk, "ok");
    INFOLOG("Worker 已注销：endpoint=%s", request.endpoint().c_str());
}

void WorkerControlGateway::ReportWorkerSnapshot(const dcp::v1::ReportWorkerSnapshotRequest& request,
                                                dcp::v1::ReportWorkerSnapshotResponse* response)
{
    response->set_master_epoch(m_masterEpoch);
    if (request.endpoint().empty() || request.worker_instance_id().empty() || request.revision() == 0) {
        WriteOperationStatus(dcp::v1::OPERATION_CODE_INVALID_ARGUMENT, "Worker 快照缺少身份或 revision",
                             response->mutable_status());
        return;
    }

    WorkerPluginSnapshot snapshot;
    snapshot.endpoint = request.endpoint();
    snapshot.workerInstanceId = request.worker_instance_id();
    snapshot.revision = request.revision();
    snapshot.supportedRouteKeys.assign(request.supported_route_keys().begin(), request.supported_route_keys().end());
    snapshot.activeTasks = request.active_tasks();
    snapshot.maxTasks = request.max_tasks();
    snapshot.plugins.assign(request.plugins().begin(), request.plugins().end());
    const SnapshotApplyResult result = m_workerDirectory->ApplySnapshot(snapshot);
    response->set_accepted_revision(m_workerDirectory->GetAcceptedSnapshotRevision(request.endpoint()));
    if (result.IsAccepted()) {
        WriteOperationStatus(dcp::v1::OPERATION_CODE_OK, result.message, response->mutable_status());
        return;
    }

    dcp::v1::OperationCode errorCode = dcp::v1::OPERATION_CODE_INVALID_ARGUMENT;
    if (result.status == SnapshotApplyStatus::kStale || result.status == SnapshotApplyStatus::kInstanceMismatch) {
        errorCode = dcp::v1::OPERATION_CODE_ALREADY_EXISTS;
    } else if (result.status == SnapshotApplyStatus::kUnregistered) {
        errorCode = dcp::v1::OPERATION_CODE_NOT_FOUND;
    }
    WriteOperationStatus(errorCode, result.message, response->mutable_status());
}

void WorkerControlGateway::ReportJobEvent(const dcp::v1::ReportJobEventRequest& request,
                                          dcp::v1::ReportJobEventResponse* response)
{
    if (m_jobManager == nullptr) {
        WriteOperationStatus(dcp::v1::OPERATION_CODE_NOT_SUPPORTED, "Master 未装配 Job 管理器",
                             response->mutable_status());
        return;
    }
    const JobEventApplyResult result = m_jobManager->ApplyEvent(request);
    WriteOperationStatus(result.code, result.message, response->mutable_status());
    response->set_accepted_revision(result.acceptedRevision);
}

void WorkerControlGateway::RegisterWorker(google::protobuf::RpcController* controller,
                                          const dcp::v1::RegisterWorkerRequest* request,
                                          dcp::v1::RegisterWorkerResponse* response, google::protobuf::Closure* done)
{
    (void)controller;
    brpc::ClosureGuard doneGuard(done);
    RegisterWorker(*request, response);
}

void WorkerControlGateway::UnregisterWorker(google::protobuf::RpcController* controller,
                                            const dcp::v1::UnregisterWorkerRequest* request,
                                            dcp::v1::UnregisterWorkerResponse* response,
                                            google::protobuf::Closure* done)
{
    (void)controller;
    brpc::ClosureGuard doneGuard(done);
    UnregisterWorker(*request, response);
}

void WorkerControlGateway::ReportWorkerSnapshot(google::protobuf::RpcController* controller,
                                                const dcp::v1::ReportWorkerSnapshotRequest* request,
                                                dcp::v1::ReportWorkerSnapshotResponse* response,
                                                google::protobuf::Closure* done)
{
    (void)controller;
    brpc::ClosureGuard doneGuard(done);
    ReportWorkerSnapshot(*request, response);
}

void WorkerControlGateway::ReportJobEvent(google::protobuf::RpcController* controller,
                                          const dcp::v1::ReportJobEventRequest* request,
                                          dcp::v1::ReportJobEventResponse* response, google::protobuf::Closure* done)
{
    (void)controller;
    brpc::ClosureGuard doneGuard(done);
    ReportJobEvent(*request, response);
}

}  // namespace dcp
