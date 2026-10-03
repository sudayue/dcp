/**
 * @file MasterControlRpc.h
 * @brief Master v3 Worker 注册、心跳与 Plugin 报告 RPC Adapter
 */

#ifndef DCP_MASTER_WORKER_MASTER_CONTROL_RPC_H
#define DCP_MASTER_WORKER_MASTER_CONTROL_RPC_H

#include <cstdint>
#include <functional>
#include <string>
#include <unordered_map>

#include "WorkerRegistration.h"
#include "master_control_v3.pb.h"

namespace dcp {

class WorkerService;

/** @brief 将 v3 Worker 控制协议映射到 WorkerService */
class MasterControlRpc final : public dcp::master::v3::MasterControlService
{
public:
    MasterControlRpc(WorkerService& workerService, WorkerProbeFunction probeWorker);

    void RegisterWorker(google::protobuf::RpcController* controller,
                        const dcp::master::v3::RegisterWorkerRequest* request,
                        dcp::master::v3::RegisterWorkerResponse* response, google::protobuf::Closure* done) override;
    void WorkerHeartbeat(google::protobuf::RpcController* controller,
                         const dcp::master::v3::WorkerHeartbeatRequest* request,
                         dcp::master::v3::WorkerHeartbeatResponse* response, google::protobuf::Closure* done) override;
    void ReportPlugins(google::protobuf::RpcController* controller,
                       const dcp::master::v3::ReportPluginsRequest* request,
                       dcp::master::v3::ReportPluginsResponse* response, google::protobuf::Closure* done) override;

    /** @brief 无 RPC 控制器版本，供单元测试直接调用 */
    void RegisterWorker(const dcp::master::v3::RegisterWorkerRequest& request,
                        dcp::master::v3::RegisterWorkerResponse* response);
    void WorkerHeartbeat(const dcp::master::v3::WorkerHeartbeatRequest& request,
                         dcp::master::v3::WorkerHeartbeatResponse* response);
    void ReportPlugins(const dcp::master::v3::ReportPluginsRequest& request,
                       dcp::master::v3::ReportPluginsResponse* response);

private:
    WorkerService& m_workerService;
    WorkerRegistration m_registration;
};

}  // namespace dcp

#endif  // DCP_MASTER_WORKER_MASTER_CONTROL_RPC_H
