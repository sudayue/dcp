/**
 * @file WorkerControlGateway.h
 * @brief Master 南向 Worker 控制网关
 */

#ifndef DCP_MASTER_GATEWAY_WORKER_CONTROL_GATEWAY_H
#define DCP_MASTER_GATEWAY_WORKER_CONTROL_GATEWAY_H

#include <cstdint>
#include <string>

#include "worker_control.pb.h"

namespace dcp {

class JobManager;
class WorkerDirectory;
class WorkerSessionInvalidator;

/** @brief 将 Worker 控制协议调用转发到 Master 核心状态 */
class WorkerControlGateway final : public dcp::v1::MasterWorkerControlService
{
public:
    /**
     * @brief 构造 Worker 控制网关
     * @param workerDirectory Worker Session 目录
     * @param jobManager 可空的 Job 编排器
     * @param sessionInvalidator 可空的 Session 失效编排器；仅目录测试可不装配
     */
    explicit WorkerControlGateway(WorkerDirectory* workerDirectory, JobManager* jobManager = nullptr,
                                  WorkerSessionInvalidator* sessionInvalidator = nullptr);

    void RegisterWorker(const dcp::v1::RegisterWorkerRequest& request, dcp::v1::RegisterWorkerResponse* response);
    void UnregisterWorker(const dcp::v1::UnregisterWorkerRequest& request, dcp::v1::UnregisterWorkerResponse* response);
    void ReportWorkerSnapshot(const dcp::v1::ReportWorkerSnapshotRequest& request,
                              dcp::v1::ReportWorkerSnapshotResponse* response);
    void ReportJobEvent(const dcp::v1::ReportJobEventRequest& request, dcp::v1::ReportJobEventResponse* response);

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

private:
    WorkerDirectory* m_workerDirectory = nullptr;              ///< 借用，不参与所有权
    JobManager* m_jobManager = nullptr;                        ///< 可空：仅目录测试可不装配 Job 管理器
    WorkerSessionInvalidator* m_sessionInvalidator = nullptr;  ///< 可空：兼容窄单元测试
    std::string m_masterEpoch;
};

}  // namespace dcp

#endif  // DCP_MASTER_GATEWAY_WORKER_CONTROL_GATEWAY_H
