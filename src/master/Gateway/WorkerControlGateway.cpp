#include "WorkerControlGateway.h"

#include <utility>

#include <brpc/closure_guard.h>

#include "Job/JobManager.h"
#include "Job/JobModel.h"
#include "Log/Log.h"
#include "Observability/PluginMetrics.h"
#include "Scheduler/WorkerDirectory.h"
#include "Security/PluginRequestAuth.h"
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

WorkerControlGateway::WorkerControlGateway(JobManager& jobManager)
    : m_jobManager(jobManager), m_masterEpoch(GenerateUuidV4())
{
}

void WorkerControlGateway::Configure(std::string controlPlaneSecret)
{
    m_controlPlaneSecret = std::move(controlPlaneSecret);
}

void WorkerControlGateway::RegisterWorker(const dcp::v1::RegisterWorkerRequest& request,
                                          dcp::v1::RegisterWorkerResponse* response)
{
    if (!AcceptNonce(request.auth_timestamp_ms(), request.auth_nonce(),
                     VerifyControlPlaneRequest(m_controlPlaneSecret, request))) {
        WriteResponse(response, ErrorCode::kInvalidArgument, "Worker 注册鉴权失败");
        return;
    }
    if (request.endpoint().empty()) {
        WriteResponse(response, ErrorCode::kInvalidArgument, "缺少 Worker endpoint");
        return;
    }

    const std::string workerInstanceId =
        request.worker_instance_id().empty() ? "legacy:" + request.endpoint() : request.worker_instance_id();
    auto& workerDirectory = m_jobManager.GetWorkerDirectory();
    workerDirectory.RegisterWorker(request.endpoint(), workerInstanceId);
    PluginMetrics::Instance().SetLiveWorkerInstances(static_cast<std::int64_t>(workerDirectory.WorkerCount()));

    response->set_code(0);
    response->set_message("ok");
    response->set_detected_endpoint(request.endpoint());
    response->set_master_epoch(m_masterEpoch);
}

void WorkerControlGateway::UnregisterWorker(const dcp::v1::UnregisterWorkerRequest& request,
                                            dcp::v1::UnregisterWorkerResponse* response)
{
    if (!AcceptNonce(request.auth_timestamp_ms(), request.auth_nonce(),
                     VerifyControlPlaneRequest(m_controlPlaneSecret, request))) {
        WriteResponse(response, ErrorCode::kInvalidArgument, "Worker 注销鉴权失败");
        return;
    }
    if (request.endpoint().empty()) {
        WriteResponse(response, ErrorCode::kInvalidArgument, "缺少 Worker endpoint");
        return;
    }

    auto& workerDirectory = m_jobManager.GetWorkerDirectory();
    if (!workerDirectory.UnregisterWorker(request.endpoint(), request.worker_instance_id())) {
        WriteResponse(response, ErrorCode::kNotFound, "Worker 不存在或实例不匹配");
        return;
    }
    PluginMetrics::Instance().SetLiveWorkerInstances(static_cast<std::int64_t>(workerDirectory.WorkerCount()));
    WriteResponse(response, ErrorCode::kOk, "ok");
    INFOLOG("Worker 已注销：endpoint=%s", request.endpoint().c_str());
}

void WorkerControlGateway::ReportWorkerSnapshot(const dcp::v1::ReportWorkerSnapshotRequest& request,
                                                dcp::v1::ReportWorkerSnapshotResponse* response)
{
    response->set_master_epoch(m_masterEpoch);
    if (!AcceptNonce(request.auth_timestamp_ms(), request.auth_nonce(),
                     VerifyControlPlaneRequest(m_controlPlaneSecret, request))) {
        WriteResponse(response, ErrorCode::kInvalidArgument, "Worker 快照上报鉴权失败");
        return;
    }
    if (request.endpoint().empty() || request.worker_instance_id().empty() || request.revision() == 0) {
        WriteResponse(response, ErrorCode::kInvalidArgument, "Worker 快照缺少身份或 revision");
        return;
    }

    auto& workerDirectory = m_jobManager.GetWorkerDirectory();
    workerDirectory.RegisterWorker(request.endpoint(), request.worker_instance_id());
    PluginMetrics::Instance().SetLiveWorkerInstances(static_cast<std::int64_t>(workerDirectory.WorkerCount()));

    WorkerPluginSnapshot snapshot;
    snapshot.endpoint = request.endpoint();
    snapshot.workerInstanceId = request.worker_instance_id();
    snapshot.revision = request.revision();
    snapshot.plugins.assign(request.plugins().begin(), request.plugins().end());
    const SnapshotApplyResult result = workerDirectory.ApplySnapshot(snapshot);

    response->set_accepted_revision(request.revision());
    if (result.IsAccepted()) {
        PluginMetrics::Instance().RecordSnapshotAccepted();
        WriteResponse(response, ErrorCode::kOk, result.message);
        return;
    }

    const ErrorCode errorCode =
        result.status == SnapshotApplyStatus::kStale ? ErrorCode::kConflict : ErrorCode::kInvalidArgument;
    WriteResponse(response, errorCode, result.message);
    PluginMetrics::Instance().RecordSnapshotRejected();
    if (result.status == SnapshotApplyStatus::kConflict) {
        PluginMetrics::Instance().RecordCatalogConflict();
    }
}

bool WorkerControlGateway::AcceptNonce(std::int64_t timestampMs, const std::string& nonce, bool signatureValid)
{
    if (m_controlPlaneSecret.empty()) {
        return true;
    }
    constexpr std::int64_t kAllowedClockSkewMs = 5 * 60 * 1000;
    const std::int64_t nowMs = CurrentUnixTimeMs();
    if (!signatureValid || nonce.empty() || timestampMs < nowMs - kAllowedClockSkewMs ||
        timestampMs > nowMs + kAllowedClockSkewMs) {
        PluginMetrics::Instance().RecordAuthenticationRejected();
        return false;
    }

    std::lock_guard<std::mutex> lock(m_authMutex);
    for (auto iterator = m_nonces.begin(); iterator != m_nonces.end();) {
        if (iterator->second < nowMs - kAllowedClockSkewMs) {
            iterator = m_nonces.erase(iterator);
        } else {
            ++iterator;
        }
    }
    const bool accepted = m_nonces.emplace(nonce, timestampMs).second;
    if (!accepted) {
        PluginMetrics::Instance().RecordAuthenticationRejected();
    }
    return accepted;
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
