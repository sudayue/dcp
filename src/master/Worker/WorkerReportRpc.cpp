/**
 * @file WorkerReportRpc.cpp
 * @brief R10 前临时保留的 legacy Worker 插件快照适配器实现
 */

#include "WorkerReportRpc.h"

#include <utility>

#include <nlohmann/json.hpp>

#include <brpc/closure_guard.h>

#include "Identity/Uuid.h"
#include "Protocol/PluginDescriptorValidation.h"
#include "WorkerService.h"

namespace dcp {
namespace {

void WriteStatus(dcp::v1::OperationCode code, const std::string& message, dcp::v1::OperationStatus* status)
{
    status->set_code(code);
    status->set_message(message);
}

}  // namespace

WorkerReportRpc::WorkerReportRpc(WorkerService& workerService)
    : m_workerService(workerService), m_masterEpoch(GenerateUuidV4())
{
}

void WorkerReportRpc::ReportWorkerSnapshot(const dcp::v1::ReportWorkerSnapshotRequest& request,
                                           dcp::v1::ReportWorkerSnapshotResponse* response)
{
    response->set_master_epoch(m_masterEpoch);
    if (request.endpoint().empty() || request.worker_instance_id().empty() || request.revision() == 0) {
        WriteStatus(dcp::v1::OPERATION_CODE_INVALID_ARGUMENT, "Worker 快照缺少身份或 revision",
                    response->mutable_status());
        return;
    }

    WorkerSnapshot snapshot;
    snapshot.endpoint = request.endpoint();
    snapshot.workerInstanceId = request.worker_instance_id();
    snapshot.revision = request.revision();
    for (const auto& protoPlugin : request.plugins()) {
        const auto& descriptor = protoPlugin.plugin_descriptor();
        const auto routeKey = BuildPluginRouteKey(descriptor);
        if (!routeKey.has_value()) {
            WriteStatus(dcp::v1::OPERATION_CODE_INVALID_ARGUMENT, "Worker 快照包含无效插件描述符",
                        response->mutable_status());
            response->set_accepted_revision(m_workerService.GetAcceptedSnapshotRevision(request.endpoint()));
            return;
        }
        // C09.1-01 起 model metadata 不再进入 Master 投影；校验保留在协议边界，语义不变
        const bool isHost = descriptor.type() == dcp::v1::PLUGIN_TYPE_HOST;
        if (!isHost) {
            const std::string modelInfoJson = ExtractModelInfoJson(descriptor).value_or("");
            if (modelInfoJson.empty() || nlohmann::json::parse(modelInfoJson, nullptr, false).is_discarded()) {
                WriteStatus(dcp::v1::OPERATION_CODE_INVALID_ARGUMENT, "Worker 快照包含无效插件描述",
                            response->mutable_status());
                response->set_accepted_revision(m_workerService.GetAcceptedSnapshotRevision(request.endpoint()));
                return;
            }
        }
        PluginView plugin;
        plugin.instanceId = protoPlugin.instance_id();
        plugin.rpcEndpoint = protoPlugin.rpc_endpoint();
        plugin.processId = protoPlugin.process_id();
        plugin.pluginId = descriptor.plugin_id();
        plugin.contractDigest = ExtractContractDigest(descriptor).value_or("");
        plugin.kind = isHost ? PluginKind::kHost : PluginKind::kModel;
        plugin.routeKey = *routeKey;
        snapshot.plugins.push_back(std::move(plugin));
    }

    const SnapshotApplyResult result = m_workerService.ApplySnapshot(snapshot);
    response->set_accepted_revision(m_workerService.GetAcceptedSnapshotRevision(request.endpoint()));
    if (result.IsAccepted()) {
        WriteStatus(dcp::v1::OPERATION_CODE_OK, result.message, response->mutable_status());
        return;
    }
    dcp::v1::OperationCode code = dcp::v1::OPERATION_CODE_INVALID_ARGUMENT;
    if (result.status == SnapshotApplyStatus::kStale || result.status == SnapshotApplyStatus::kInstanceMismatch) {
        code = dcp::v1::OPERATION_CODE_ALREADY_EXISTS;
    } else if (result.status == SnapshotApplyStatus::kUnregistered) {
        code = dcp::v1::OPERATION_CODE_NOT_FOUND;
    }
    WriteStatus(code, result.message, response->mutable_status());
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

}  // namespace dcp
