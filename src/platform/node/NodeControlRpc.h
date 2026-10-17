/**
 * @file NodeControlRpc.h
 * @brief v11 节点注册、心跳与 Plugin 报告 RPC Adapter
 */

#ifndef DCP_PLATFORM_NODE_NODE_CONTROL_RPC_H
#define DCP_PLATFORM_NODE_NODE_CONTROL_RPC_H

#include <cstdint>
#include <functional>
#include <string>
#include <unordered_map>

#include "NodeRegistration.h"
#include "node_control_v11.pb.h"

namespace dcp {

class NodeService;

/** @brief 将 v11 节点控制协议映射到节点目录运行时。 */
class NodeControlRpc final : public dcp::node::v11::NodeControlService
{
public:
    NodeControlRpc(NodeService& workerService, NodeProbeFunction probeWorker, std::string controlInstanceId = {});

    void RegisterWorker(
        google::protobuf::RpcController* controller, const dcp::node::v11::RegisterWorkerRequest* request,
        dcp::node::v11::RegisterWorkerResponse* response, google::protobuf::Closure* done
    ) override;
    void WorkerHeartbeat(
        google::protobuf::RpcController* controller, const dcp::node::v11::WorkerHeartbeatRequest* request,
        dcp::node::v11::WorkerHeartbeatResponse* response, google::protobuf::Closure* done
    ) override;
    void ReportPlugins(
        google::protobuf::RpcController* controller, const dcp::node::v11::ReportPluginsRequest* request,
        dcp::node::v11::ReportPluginsResponse* response, google::protobuf::Closure* done
    ) override;

    /** @brief 无 RPC 控制器版本，供单元测试直接调用 */
    void RegisterWorker(
        const dcp::node::v11::RegisterWorkerRequest& request, dcp::node::v11::RegisterWorkerResponse* response
    );
    void WorkerHeartbeat(
        const dcp::node::v11::WorkerHeartbeatRequest& request, dcp::node::v11::WorkerHeartbeatResponse* response
    );
    void ReportPlugins(
        const dcp::node::v11::ReportPluginsRequest& request, dcp::node::v11::ReportPluginsResponse* response
    );

private:
    NodeService& m_nodeService;
    NodeRegistration m_registration;
    std::string m_controlInstanceId;
};

}  // namespace dcp

#endif  // DCP_PLATFORM_NODE_NODE_CONTROL_RPC_H
