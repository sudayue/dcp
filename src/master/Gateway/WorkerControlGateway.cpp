#include "WorkerControlGateway.h"

#include <utility>

#include <brpc/closure_guard.h>

#include "Job/JobModel.h"
#include "Log/Log.h"
#include "Scheduler/WorkerDirectory.h"
#include "Uuid/Uuid.h"

namespace dcp {
namespace {

template <typename TResponse>
void WriteResponse(TResponse* response, ErrorCode code, const std::string& message)
{
    response->set_code(static_cast<int>(code));
    response->set_message(message);
}

}  // namespace

WorkerControlGateway::WorkerControlGateway(WorkerDirectory& workerDirectory)
    : m_workerDirectory(workerDirectory), m_masterEpoch(GenerateUuidV4())
{
}

void WorkerControlGateway::RegisterWorker(const dcp::v1::RegisterWorkerRequest& request,
                                          dcp::v1::RegisterWorkerResponse* response)
{
    if (request.endpoint().empty()) {
        WriteResponse(response, ErrorCode::kInvalidArgument, "缺少 Worker endpoint");
        return;
    }

    const std::string workerInstanceId =
        request.worker_instance_id().empty() ? "legacy:" + request.endpoint() : request.worker_instance_id();
    m_workerDirectory.RegisterWorker(request.endpoint(), workerInstanceId);

    response->set_code(0);
    response->set_message("ok");
    response->set_detected_endpoint(request.endpoint());
    response->set_master_epoch(m_masterEpoch);
}

void WorkerControlGateway::UnregisterWorker(const dcp::v1::UnregisterWorkerRequest& request,
                                            dcp::v1::UnregisterWorkerResponse* response)
{
    if (request.endpoint().empty()) {
        WriteResponse(response, ErrorCode::kInvalidArgument, "缺少 Worker endpoint");
        return;
    }

    if (!m_workerDirectory.UnregisterWorker(request.endpoint(), request.worker_instance_id())) {
        WriteResponse(response, ErrorCode::kNotFound, "Worker 不存在或实例不匹配");
        return;
    }
    WriteResponse(response, ErrorCode::kOk, "ok");
    INFOLOG("Worker 已注销：endpoint=%s", request.endpoint().c_str());
}

void WorkerControlGateway::ReportWorkerSnapshot(const dcp::v1::ReportWorkerSnapshotRequest& request,
                                                dcp::v1::ReportWorkerSnapshotResponse* response)
{
    response->set_master_epoch(m_masterEpoch);
    if (request.endpoint().empty() || request.worker_instance_id().empty() || request.revision() == 0) {
        WriteResponse(response, ErrorCode::kInvalidArgument, "Worker 快照缺少身份或 revision");
        return;
    }

    m_workerDirectory.RegisterWorker(request.endpoint(), request.worker_instance_id());

    WorkerPluginSnapshot snapshot;
    snapshot.endpoint = request.endpoint();
    snapshot.workerInstanceId = request.worker_instance_id();
    snapshot.revision = request.revision();
    snapshot.plugins.assign(request.plugins().begin(), request.plugins().end());
    const SnapshotApplyResult result = m_workerDirectory.ApplySnapshot(snapshot);

    response->set_accepted_revision(request.revision());
    if (result.IsAccepted()) {
        WriteResponse(response, ErrorCode::kOk, result.message);
        return;
    }

    const ErrorCode errorCode =
        result.status == SnapshotApplyStatus::kStale ? ErrorCode::kConflict : ErrorCode::kInvalidArgument;
    WriteResponse(response, errorCode, result.message);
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

}  // namespace dcp
