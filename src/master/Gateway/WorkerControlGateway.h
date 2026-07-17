/**
 * @file WorkerControlGateway.h
 * @brief Master 南向 Worker 控制网关
 */

#ifndef DCP_MASTER_GATEWAY_WORKER_CONTROL_GATEWAY_H
#define DCP_MASTER_GATEWAY_WORKER_CONTROL_GATEWAY_H

#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>

#include "MasterWorkerControl.pb.h"
#include "Scheduler/WorkerDirectory.h"

namespace dcp {

/** @brief 将 Worker 控制协议调用转发到 Master 核心状态 */
class WorkerControlGateway final : public dcp::v1::MasterWorkerControlService
{
public:
    explicit WorkerControlGateway(WorkerDirectory& workerDirectory);

    /** @brief 设置控制面共享密钥；空值表示不校验签名 */
    void Configure(std::string controlPlaneSecret);

    void RegisterWorker(const dcp::v1::RegisterWorkerRequest& request, dcp::v1::RegisterWorkerResponse* response);
    void UnregisterWorker(const dcp::v1::UnregisterWorkerRequest& request, dcp::v1::UnregisterWorkerResponse* response);
    void ReportWorkerSnapshot(const dcp::v1::ReportWorkerSnapshotRequest& request,
                              dcp::v1::ReportWorkerSnapshotResponse* response);

    void RegisterWorker(google::protobuf::RpcController* controller, const dcp::v1::RegisterWorkerRequest* request,
                        dcp::v1::RegisterWorkerResponse* response, google::protobuf::Closure* done) override;
    void UnregisterWorker(google::protobuf::RpcController* controller, const dcp::v1::UnregisterWorkerRequest* request,
                          dcp::v1::UnregisterWorkerResponse* response, google::protobuf::Closure* done) override;
    void ReportWorkerSnapshot(google::protobuf::RpcController* controller,
                              const dcp::v1::ReportWorkerSnapshotRequest* request,
                              dcp::v1::ReportWorkerSnapshotResponse* response,
                              google::protobuf::Closure* done) override;

private:
    bool AcceptNonce(std::int64_t timestampMs, const std::string& nonce, bool signatureValid);

    WorkerDirectory& m_workerDirectory;
    std::string m_controlPlaneSecret;
    std::string m_masterEpoch;
    std::mutex m_authMutex;
    std::unordered_map<std::string, std::int64_t> m_nonces;
};

}  // namespace dcp

#endif  // DCP_MASTER_GATEWAY_WORKER_CONTROL_GATEWAY_H
