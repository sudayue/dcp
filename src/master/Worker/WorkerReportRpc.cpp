/**
 * @file WorkerReportRpc.cpp
 * @brief Master 南向 Worker 上报 RPC 适配器实现
 */

#include "WorkerReportRpc.h"

#include <algorithm>

#include <brpc/closure_guard.h>
#include <google/protobuf/util/json_util.h>

#include "Identity/Uuid.h"
#include "Job/JobRegistry.h"
#include "Log/Log.h"
#include "Protocol/PluginDescriptorValidation.h"
#include "Worker/WorkerService.h"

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

/** @brief 将 Proto JobState 转换为内部 JobState */
JobState ProtoJobStateToInternal(dcp::v1::JobState state)
{
    switch (state) {
        case dcp::v1::JOB_STATE_PENDING:
            return JobState::kPending;
        case dcp::v1::JOB_STATE_RUNNING:
            return JobState::kRunning;
        case dcp::v1::JOB_STATE_SUCCEEDED:
            return JobState::kSucceeded;
        case dcp::v1::JOB_STATE_FAILED:
            return JobState::kFailed;
        default:
            return JobState::kPending;
    }
}

/** @brief 将内部 JobEventCode 转换为 Proto OperationCode */
dcp::v1::OperationCode JobEventCodeToProto(JobEventCode code)
{
    switch (code) {
        case JobEventCode::kOk:
            return dcp::v1::OPERATION_CODE_OK;
        case JobEventCode::kNotFound:
            return dcp::v1::OPERATION_CODE_NOT_FOUND;
        case JobEventCode::kInvalidArgument:
            return dcp::v1::OPERATION_CODE_INVALID_ARGUMENT;
        case JobEventCode::kAlreadyExists:
            return dcp::v1::OPERATION_CODE_ALREADY_EXISTS;
        case JobEventCode::kUnavailable:
            return dcp::v1::OPERATION_CODE_UNAVAILABLE;
        case JobEventCode::kInternalError:
        default:
            return dcp::v1::OPERATION_CODE_INTERNAL_ERROR;
    }
}

}  // namespace

WorkerReportRpc::WorkerReportRpc(WorkerService& workerService, JobRegistry& jobRegistry)
    : m_workerService(workerService), m_jobRegistry(jobRegistry), m_masterEpoch(GenerateUuidV4())
{
}

void WorkerReportRpc::RegisterWorker(const dcp::v1::RegisterWorkerRequest& request,
                                     dcp::v1::RegisterWorkerResponse* response)
{
    if (request.endpoint().empty() || request.worker_instance_id().empty()) {
        WriteResponse(response, ErrorCode::kInvalidArgument, "缺少 Worker endpoint 或 instance_id");
        return;
    }

    const WorkerRegisterMode registerMode =
        request.only_if_absent() ? WorkerRegisterMode::kOnlyIfAbsent : WorkerRegisterMode::kReplaceExisting;
    const WorkerRegisterResult registerResult =
        m_workerService.RegisterWorker(request.endpoint(), request.worker_instance_id(), registerMode);
    if (!registerResult.accepted) {
        if (registerResult.status == WorkerRegisterStatus::kEndpointOccupied) {
            response->set_disposition(dcp::v1::REGISTER_WORKER_DISPOSITION_ENDPOINT_OCCUPIED);
            WriteResponse(response, ErrorCode::kAlreadyExists, "Worker endpoint 已由其他实例占用");
            return;
        }
        WriteResponse(response, ErrorCode::kInvalidArgument, "Worker 会话登记失败");
        return;
    }

    response->set_code(0);
    response->set_message("ok");
    response->set_detected_endpoint(request.endpoint());
    response->set_master_epoch(m_masterEpoch);
    response->set_disposition(dcp::v1::REGISTER_WORKER_DISPOSITION_ACCEPTED);
}

void WorkerReportRpc::UnregisterWorker(const dcp::v1::UnregisterWorkerRequest& request,
                                       dcp::v1::UnregisterWorkerResponse* response)
{
    if (request.endpoint().empty() || request.worker_instance_id().empty()) {
        WriteResponse(response, ErrorCode::kInvalidArgument, "缺少 Worker endpoint 或 instance_id");
        return;
    }

    const bool removed = m_workerService.UnregisterWorker(request.endpoint(), request.worker_instance_id());
    if (!removed) {
        WriteResponse(response, ErrorCode::kNotFound, "Worker 不存在或实例不匹配");
        return;
    }
    WriteResponse(response, ErrorCode::kOk, "ok");
    INFOLOG("Worker 已注销：endpoint=%s", request.endpoint().c_str());
}

void WorkerReportRpc::ReportWorkerSnapshot(const dcp::v1::ReportWorkerSnapshotRequest& request,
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
    // 从插件描述符派生 route_key（proto 中 supported_route_keys 已 reserved）
    for (const auto& plugin : request.plugins()) {
        auto routeKey = BuildPluginRouteKey(plugin.plugin_descriptor());
        if (routeKey.has_value()) {
            snapshot.supportedRouteKeys.push_back(std::move(*routeKey));
        }
    }
    std::sort(snapshot.supportedRouteKeys.begin(), snapshot.supportedRouteKeys.end());
    snapshot.supportedRouteKeys.erase(
        std::unique(snapshot.supportedRouteKeys.begin(), snapshot.supportedRouteKeys.end()),
        snapshot.supportedRouteKeys.end());
    snapshot.activeTasks = request.active_tasks();
    snapshot.maxTasks = request.max_tasks();
    snapshot.plugins.assign(request.plugins().begin(), request.plugins().end());
    const SnapshotApplyResult result = m_workerService.ApplySnapshot(snapshot);
    response->set_accepted_revision(m_workerService.GetAcceptedSnapshotRevision(request.endpoint()));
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

void WorkerReportRpc::ReportJobEvent(const dcp::v1::ReportJobEventRequest& request,
                                     dcp::v1::ReportJobEventResponse* response)
{
    // 将 Proto 请求转换为内部 WorkerJobEvent
    WorkerJobEvent event;
    event.endpoint = request.endpoint();
    event.workerInstanceId = request.worker_instance_id();
    event.jobId = request.job_id();
    event.revision = request.event_revision();
    event.state = ProtoJobStateToInternal(request.state());
    event.progressPercent = request.progress_percent();
    event.errorMessage = request.error_message();
    // 将 protobuf Struct 结果序列化为 JSON 字符串
    if (request.result().fields().size() > 0) {
        google::protobuf::util::JsonPrintOptions jsonOptions;
        jsonOptions.preserve_proto_field_names = true;
        google::protobuf::util::MessageToJsonString(request.result(), &event.resultJson, jsonOptions);
    }

    const WorkerDispatchTarget target{event.endpoint, event.workerInstanceId};
    const bool workerAvailable = m_workerService.IsWorkerAvailable(target.endpoint, target.workerInstanceId);
    const JobEventApplyResult result = m_jobRegistry.ApplyWorkerEvent(event, workerAvailable);
    WriteOperationStatus(JobEventCodeToProto(result.code), result.message, response->mutable_status());
    response->set_accepted_revision(result.acceptedRevision);
}

void WorkerReportRpc::RegisterWorker(google::protobuf::RpcController* controller,
                                     const dcp::v1::RegisterWorkerRequest* request,
                                     dcp::v1::RegisterWorkerResponse* response, google::protobuf::Closure* done)
{
    (void)controller;
    brpc::ClosureGuard doneGuard(done);
    RegisterWorker(*request, response);
}

void WorkerReportRpc::UnregisterWorker(google::protobuf::RpcController* controller,
                                       const dcp::v1::UnregisterWorkerRequest* request,
                                       dcp::v1::UnregisterWorkerResponse* response, google::protobuf::Closure* done)
{
    (void)controller;
    brpc::ClosureGuard doneGuard(done);
    UnregisterWorker(*request, response);
}

void WorkerReportRpc::ReportWorkerSnapshot(google::protobuf::RpcController* controller,
                                           const dcp::v1::ReportWorkerSnapshotRequest* request,
                                           dcp::v1::ReportWorkerSnapshotResponse* response,
                                           google::protobuf::Closure* done)
{
    (void)controller;
    brpc::ClosureGuard doneGuard(done);
    ReportWorkerSnapshot(*request, response);
}

void WorkerReportRpc::ReportJobEvent(google::protobuf::RpcController* controller,
                                     const dcp::v1::ReportJobEventRequest* request,
                                     dcp::v1::ReportJobEventResponse* response, google::protobuf::Closure* done)
{
    (void)controller;
    brpc::ClosureGuard doneGuard(done);
    ReportJobEvent(*request, response);
}

}  // namespace dcp
