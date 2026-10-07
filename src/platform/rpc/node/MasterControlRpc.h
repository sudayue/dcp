/**
 * @file MasterControlRpc.h
 * @brief v4 节点注册、心跳与 Plugin 报告 RPC Adapter
 */

#ifndef DCP_PLATFORM_RPC_NODE_MASTER_CONTROL_RPC_H
#define DCP_PLATFORM_RPC_NODE_MASTER_CONTROL_RPC_H

#include <cstdint>
#include <functional>
#include <string>
#include <unordered_map>

#include "node_control_v4.pb.h"
#include "runtime/node/WorkerRegistration.h"

namespace dcp {

class WorkerService;

/** @brief 将 v4 节点控制协议映射到节点目录运行时。 */
class MasterControlRpc final : public dcp::node::v4::NodeControlService
{
public:
    MasterControlRpc(WorkerService& workerService, WorkerProbeFunction probeWorker, std::string controlInstanceId = {});

    void RegisterWorker(
        google::protobuf::RpcController* controller, const dcp::node::v4::RegisterWorkerRequest* request,
        dcp::node::v4::RegisterWorkerResponse* response, google::protobuf::Closure* done
    ) override;
    void WorkerHeartbeat(
        google::protobuf::RpcController* controller, const dcp::node::v4::WorkerHeartbeatRequest* request,
        dcp::node::v4::WorkerHeartbeatResponse* response, google::protobuf::Closure* done
    ) override;
    void ReportPlugins(
        google::protobuf::RpcController* controller, const dcp::node::v4::ReportPluginsRequest* request,
        dcp::node::v4::ReportPluginsResponse* response, google::protobuf::Closure* done
    ) override;

    /** @brief 无 RPC 控制器版本，供单元测试直接调用 */
    void RegisterWorker(
        const dcp::node::v4::RegisterWorkerRequest& request, dcp::node::v4::RegisterWorkerResponse* response
    );
    void WorkerHeartbeat(
        const dcp::node::v4::WorkerHeartbeatRequest& request, dcp::node::v4::WorkerHeartbeatResponse* response
    );
    void ReportPlugins(
        const dcp::node::v4::ReportPluginsRequest& request, dcp::node::v4::ReportPluginsResponse* response
    );

private:
    WorkerService& m_workerService;
    WorkerRegistration m_registration;
    std::string m_controlInstanceId;
};

}  // namespace dcp

#endif  // DCP_PLATFORM_RPC_NODE_MASTER_CONTROL_RPC_H
