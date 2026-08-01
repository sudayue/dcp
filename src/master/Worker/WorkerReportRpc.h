/**
 * @file WorkerReportRpc.h
 * @brief Master 南向 Worker 上报 RPC 适配器
 *
 * 纯协议适配层：Register/Unregister/Snapshot → WorkerService，JobEvent → JobRegistry。
 * 所有生产依赖通过引用传入，不持有状态。
 */

#ifndef DCP_MASTER_WORKER_WORKER_REPORT_RPC_H
#define DCP_MASTER_WORKER_WORKER_REPORT_RPC_H

#include <string>

#include "worker_control.pb.h"

namespace dcp {

class JobRegistry;
class WorkerService;

/** @brief 将 Worker 控制协议调用转发到 WorkerService 和 JobRegistry */
class WorkerReportRpc final : public dcp::v1::MasterWorkerControlService
{
public:
    /**
     * @brief 构造 Worker 上报 RPC 适配器
     * @param workerService Worker 状态权威
     * @param jobRegistry Job 投影注册表
     */
    WorkerReportRpc(WorkerService& workerService, JobRegistry& jobRegistry);

    void RegisterWorker(google::protobuf::RpcController* controller, const dcp::v1::RegisterWorkerRequest* request,
                        dcp::v1::RegisterWorkerResponse* response, google::protobuf::Closure* done) override;
    void UnregisterWorker(google::protobuf::RpcController* controller, const dcp::v1::UnregisterWorkerRequest* request,
                          dcp::v1::UnregisterWorkerResponse* response, google::protobuf::Closure* done) override;
    void ReportWorkerSnapshot(google::protobuf::RpcController* controller,
                              const dcp::v1::ReportWorkerSnapshotRequest* request,
                              dcp::v1::ReportWorkerSnapshotResponse* response,
                              google::protobuf::Closure* done) override;
    void ReportJobEvent(google::protobuf::RpcController* controller, const dcp::v1::ReportJobEventRequest* request,
                        dcp::v1::ReportJobEventResponse* response, google::protobuf::Closure* done) override;

    /** @brief 无 RPC 控制器版本，供单元测试直接调用 */
    void RegisterWorker(const dcp::v1::RegisterWorkerRequest& request, dcp::v1::RegisterWorkerResponse* response);
    void UnregisterWorker(const dcp::v1::UnregisterWorkerRequest& request,
                          dcp::v1::UnregisterWorkerResponse* response);
    void ReportWorkerSnapshot(const dcp::v1::ReportWorkerSnapshotRequest& request,
                              dcp::v1::ReportWorkerSnapshotResponse* response);
    void ReportJobEvent(const dcp::v1::ReportJobEventRequest& request, dcp::v1::ReportJobEventResponse* response);

private:
    WorkerService& m_workerService;
    JobRegistry& m_jobRegistry;
    std::string m_masterEpoch;
};

}  // namespace dcp

#endif  // DCP_MASTER_WORKER_WORKER_REPORT_RPC_H
