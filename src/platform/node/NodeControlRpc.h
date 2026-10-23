/**
 * @file NodeControlRpc.h
 * @brief v14 节点注册、心跳与 Plugin 报告 RPC Adapter
 */

#ifndef DCP_PLATFORM_NODE_NODE_CONTROL_RPC_H
#define DCP_PLATFORM_NODE_NODE_CONTROL_RPC_H

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>

#include <bthread/mutex.h>

#include "NodeRegistration.h"
#include "dcp/ProtocolNamespaces.h"
#include "infra/memory/MemoryBudget.h"
#include "node_control.pb.h"

namespace dcp {

class NodeService;

/** @brief 将 v14 节点控制协议映射到节点目录运行时。 */
class NodeControlRpc final : public dcp::rpc::node::NodeControlService
{
public:
    using ReportClock = std::function<std::chrono::steady_clock::time_point()>;
    NodeControlRpc(
        NodeService& workerService, NodeProbeFunction probeWorker, std::string controlInstanceId = {},
        ReportClock reportClock = [] { return std::chrono::steady_clock::now(); },
        std::shared_ptr<memory::MemoryBudget> memoryBudget = {}
    );

    void RegisterWorker(
        google::protobuf::RpcController* controller, const dcp::rpc::node::RegisterWorkerRequest* request,
        dcp::rpc::node::RegisterWorkerResponse* response, google::protobuf::Closure* done
    ) override;
    void WorkerHeartbeat(
        google::protobuf::RpcController* controller, const dcp::rpc::node::WorkerHeartbeatRequest* request,
        dcp::rpc::node::WorkerHeartbeatResponse* response, google::protobuf::Closure* done
    ) override;
    void ReportPluginsChunk(
        google::protobuf::RpcController* controller, const dcp::rpc::node::ReportPluginsChunkRequest* request,
        dcp::rpc::node::ReportPluginsChunkResponse* response, google::protobuf::Closure* done
    ) override;

    /** @brief 无 RPC 控制器版本，供单元测试直接调用 */
    void RegisterWorker(
        const dcp::rpc::node::RegisterWorkerRequest& request, dcp::rpc::node::RegisterWorkerResponse* response
    );
    void WorkerHeartbeat(
        const dcp::rpc::node::WorkerHeartbeatRequest& request, dcp::rpc::node::WorkerHeartbeatResponse* response
    );
    void ReportPluginsChunk(
        const dcp::rpc::node::ReportPluginsChunkRequest& request, dcp::rpc::node::ReportPluginsChunkResponse* response
    );
    /** @brief 精确释放失租或被替换实例的未完成报告，不影响同端点的新实例。 */
    void DiscardReport(const NodeSessionIdentity& session);

private:
    struct PendingReport
    {
        enum class Phase
        {
            kReceiving,
            kCommitting,
        };
        memory::MemoryLease memory;
        NodePluginReport report;
        std::uint32_t total = 0;
        std::size_t encodedBytes = 0;
        std::chrono::steady_clock::time_point deadline;
        Phase phase = Phase::kReceiving;
    };
    void ExpireReports(std::chrono::steady_clock::time_point now);
    void ReleaseCommittedReport(const NodeSessionIdentity& session, std::uint64_t reportSequence);
    NodeService& m_nodeService;
    NodeRegistration m_registration;
    std::string m_controlInstanceId;
    ReportClock m_reportClock;
    std::shared_ptr<memory::MemoryBudget> m_memoryBudget;
    bthread::Mutex m_reportMutex;
    std::unordered_map<std::string, PendingReport> m_reports;
    std::size_t m_reportBytes = 0;
};

}  // namespace dcp

#endif  // DCP_PLATFORM_NODE_NODE_CONTROL_RPC_H
