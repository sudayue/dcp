/**
 * @file MasterControlV2Rpc.h
 * @brief Master v2 Worker 注册、心跳与 Plugin 报告 RPC Adapter
 */

#ifndef DCP_MASTER_WORKER_MASTER_CONTROL_V2_RPC_H
#define DCP_MASTER_WORKER_MASTER_CONTROL_V2_RPC_H

#include <cstdint>
#include <functional>
#include <string>
#include <unordered_map>

#include <bthread/mutex.h>

#include "WorkerProbeClient.h"
#include "master_control_v2.pb.h"

namespace dcp {

class WorkerService;

using WorkerProbeFunction = std::function<WorkerProbeResult(const std::string&)>;

/** @brief 将 v2 Worker 控制协议映射到 WorkerService */
class MasterControlV2Rpc final : public dcp::master::v2::MasterControlService
{
public:
    MasterControlV2Rpc(WorkerService& workerService, WorkerProbeFunction probeWorker);

    void RegisterWorker(google::protobuf::RpcController* controller,
                        const dcp::master::v2::RegisterWorkerRequest* request,
                        dcp::master::v2::RegisterWorkerResponse* response, google::protobuf::Closure* done) override;
    void WorkerHeartbeat(google::protobuf::RpcController* controller,
                         const dcp::master::v2::WorkerHeartbeatRequest* request,
                         dcp::master::v2::WorkerHeartbeatResponse* response, google::protobuf::Closure* done) override;
    void ReportPlugins(google::protobuf::RpcController* controller,
                       const dcp::master::v2::ReportPluginsRequest* request,
                       dcp::master::v2::ReportPluginsResponse* response, google::protobuf::Closure* done) override;

    /** @brief 无 RPC 控制器版本，供单元测试直接调用 */
    void RegisterWorker(const dcp::master::v2::RegisterWorkerRequest& request,
                        dcp::master::v2::RegisterWorkerResponse* response);
    void WorkerHeartbeat(const dcp::master::v2::WorkerHeartbeatRequest& request,
                         dcp::master::v2::WorkerHeartbeatResponse* response);
    void ReportPlugins(const dcp::master::v2::ReportPluginsRequest& request,
                       dcp::master::v2::ReportPluginsResponse* response);

private:
    using RegistrationTicket = std::uint64_t;

    WorkerService& m_workerService;
    WorkerProbeFunction m_probeWorker;
    bthread::Mutex m_registrationMutex;
    RegistrationTicket m_registrationSeq = 0;
    std::unordered_map<std::string, RegistrationTicket> m_latestTicket;
};

}  // namespace dcp

#endif  // DCP_MASTER_WORKER_MASTER_CONTROL_V2_RPC_H
