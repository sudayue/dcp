#include "WorkerControlGateway.h"

#include <utility>

#include <brpc/closure_guard.h>

#include "Log/Log.h"
#include "Scheduler/LegacyRouteResolver.h"
#include "Scheduler/WorkerDirectory.h"
#include "Base/Uuid.h"

namespace dcp {
namespace {

enum class ErrorCode
{
    kOk = 0,
    kInvalidArgument = 1001,
    kNotFound = 1002,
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

WorkerControlGateway::WorkerControlGateway(WorkerDirectory* workerDirectory, LegacyRouteResolver* legacyResolver,
                                           RouteJobCoordinator* routeJobCoordinator)
    : m_workerDirectory(workerDirectory), m_legacyResolver(legacyResolver), m_routeJobCoordinator(routeJobCoordinator),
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

    m_workerDirectory->RegisterWorker(request.endpoint(), request.worker_instance_id());
    if (m_routeJobCoordinator != nullptr) {
        m_routeJobCoordinator->SweepUnavailableWorkers();
    }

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

    if (!m_workerDirectory->UnregisterWorker(request.endpoint(), request.worker_instance_id())) {
        WriteResponse(response, ErrorCode::kNotFound, "Worker 不存在或实例不匹配");
        return;
    }
    m_legacyResolver->OnWorkerRemoved(request.endpoint(), request.worker_instance_id());
    if (m_routeJobCoordinator != nullptr) {
        m_routeJobCoordinator->FailJobsForWorker(request.endpoint(), request.worker_instance_id(), "Worker 已注销");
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

    // 仅在 endpoint 尚未注册时建立会话（首次注册 / Master 重启后自愈）；
    // 已存在则交给 ApplySnapshot 按 (endpoint, instance_id) 精确匹配更新，
    // 绝不在快照路径上替换不同实例--避免旧 Worker 覆盖新实例，并防止
    // 重置 hasSnapshot 绕过 revision 旧快照检查。身份建立/替换只走 RegisterWorker RPC。
    if (!m_workerDirectory->HasWorker(request.endpoint())) {
        m_workerDirectory->RegisterWorker(request.endpoint(), request.worker_instance_id());
    }

    WorkerPluginSnapshot snapshot;
    snapshot.endpoint = request.endpoint();
    snapshot.workerInstanceId = request.worker_instance_id();
    snapshot.revision = request.revision();
    snapshot.supportedRouteKeys.assign(request.supported_route_keys().begin(), request.supported_route_keys().end());
    snapshot.activeTasks = request.active_tasks();
    snapshot.maxTasks = request.max_tasks();
    snapshot.legacyPluginRoutes.assign(request.legacy_plugin_routes().begin(), request.legacy_plugin_routes().end());
    snapshot.compatibilityPlugins.assign(request.compatibility_plugins().begin(),
                                         request.compatibility_plugins().end());
    // 拆分应用：兼容字段校验+存储走 LegacyRouteResolver，route_key 核心走 WorkerDirectory。
    const SnapshotApplyResult result = m_legacyResolver->ApplySnapshotWithCompat(snapshot);
    if (m_routeJobCoordinator != nullptr) {
        m_routeJobCoordinator->SweepUnavailableWorkers();
    }

    response->set_accepted_revision(request.revision());
    if (result.IsAccepted()) {
        WriteOperationStatus(dcp::v1::OPERATION_CODE_OK, result.message, response->mutable_status());
        return;
    }

    const dcp::v1::OperationCode errorCode = result.status == SnapshotApplyStatus::kStale
                                                 ? dcp::v1::OPERATION_CODE_ALREADY_EXISTS
                                                 : dcp::v1::OPERATION_CODE_INVALID_ARGUMENT;
    WriteOperationStatus(errorCode, result.message, response->mutable_status());
}

void WorkerControlGateway::ReportJobEvent(const dcp::v1::ReportJobEventRequest& request,
                                          dcp::v1::ReportJobEventResponse* response)
{
    if (m_routeJobCoordinator == nullptr) {
        WriteOperationStatus(dcp::v1::OPERATION_CODE_NOT_SUPPORTED, "Master 未装配 route Job 协调器",
                             response->mutable_status());
        return;
    }
    const JobEventApplyResult result = m_routeJobCoordinator->ApplyEvent(request);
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
