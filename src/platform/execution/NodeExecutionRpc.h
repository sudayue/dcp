/** @file NodeExecutionRpc.h
 * @brief 节点探测、任务发布及正文流边界。
 */
#ifndef DCP_PLATFORM_EXECUTION_NODE_EXECUTION_RPC_H
#define DCP_PLATFORM_EXECUTION_NODE_EXECUTION_RPC_H

#include <cstddef>
#include <string>

#include "node_execution.pb.h"
#include "task_lifecycle.pb.h"
#include "transport/TaskStream.h"

namespace brpc {
class Server;
}  // namespace brpc
namespace dcp {
class NodeExecutionService;
class ExecutionPublication;
class NodeExecutionRpc final : public dcp::node::NodeExecutionService, public dcp::execution::ExecutionControlService
{
public:
    /** @brief 注册本适配对象的功能服务，Server 不接管对象所有权。 */
    bool RegisterServices(brpc::Server& server);
    /** @brief 借用 NodeExecutionService；调用方先关闭接纳并排空服务，再销毁适配器及业务服务。 */
    NodeExecutionRpc(
        dcp::NodeExecutionService& tasks, ExecutionPublication& publication, std::string nodeInstanceId,
        std::size_t maxInputSize = 16 * 1024 * 1024
    );
    void
    PublishTask(google::protobuf::RpcController*, const dcp::task::TaskAssignment*, dcp::task::BoundTaskResponse*, google::protobuf::Closure*)
        override;
    void CloseStreams();
    bool WaitStreamsDrained(std::chrono::milliseconds timeout);
    void WorkerProbe(
        google::protobuf::RpcController* controller, const dcp::node::WorkerProbeRequest* request,
        dcp::node::WorkerProbeResponse* response, google::protobuf::Closure* done
    ) override;
    void
    CancelExecution(google::protobuf::RpcController*, const dcp::execution::CancelExecutionRequest*, dcp::execution::ExecutionControlResponse*, google::protobuf::Closure*)
        override;
    void
    QueryExecutionState(google::protobuf::RpcController*, const dcp::execution::QueryExecutionStateRequest*, dcp::execution::ExecutionStateResponse*, google::protobuf::Closure*)
        override;

private:
    dcp::NodeExecutionService& m_tasks;
    ExecutionPublication& m_publication;
    TaskRelay m_relay;
    std::string m_nodeInstanceId;
    std::size_t m_maxInputSize;
};
}  // namespace dcp

#endif  // DCP_PLATFORM_EXECUTION_NODE_EXECUTION_RPC_H
