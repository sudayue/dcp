/**
 * @file WorkerReportRpc.h
 * @brief R10 前临时保留的 legacy Worker 插件快照适配器
 */

#ifndef DCP_MASTER_WORKER_WORKER_REPORT_RPC_H
#define DCP_MASTER_WORKER_WORKER_REPORT_RPC_H

#include <string>

#include "worker_control.pb.h"

namespace dcp {

class WorkerService;

/** @brief 只将 legacy Plugin 快照投影转发到 WorkerService */
class WorkerReportRpc final : public dcp::v1::MasterWorkerControlService
{
public:
    explicit WorkerReportRpc(WorkerService& workerService);

    void ReportWorkerSnapshot(google::protobuf::RpcController* controller,
                              const dcp::v1::ReportWorkerSnapshotRequest* request,
                              dcp::v1::ReportWorkerSnapshotResponse* response,
                              google::protobuf::Closure* done) override;

    void ReportWorkerSnapshot(const dcp::v1::ReportWorkerSnapshotRequest& request,
                              dcp::v1::ReportWorkerSnapshotResponse* response);

private:
    WorkerService& m_workerService;
    std::string m_masterEpoch;
};

}  // namespace dcp

#endif  // DCP_MASTER_WORKER_WORKER_REPORT_RPC_H
