/** @file NodeExecutionRpc.h
 * @brief v12 节点探测、任务发布及正文流边界。
 */
#ifndef DCP_PLATFORM_EXECUTION_NODE_EXECUTION_RPC_H
#define DCP_PLATFORM_EXECUTION_NODE_EXECUTION_RPC_H

#include <cstddef>
#include <string>

#include "node_execution_v12.pb.h"
#include "task_lifecycle.pb.h"
#include "transport/TaskStream.h"

namespace brpc {
class Server;
}  // namespace brpc
namespace dcp {
class NodeExecutionService;
class ExecutionPublication;
class NodeExecutionRpc final : public node::v12::NodeExecutionService, public execution::v12::ExecutionControlService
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
    PublishTask(google::protobuf::RpcController*, const task::v12::TaskAssignment*, task::v12::BoundTaskResponse*, google::protobuf::Closure*)
        override;
    void CloseStreams();
    bool WaitStreamsDrained(std::chrono::milliseconds timeout);
    void WorkerProbe(
        google::protobuf::RpcController* controller, const node::v12::WorkerProbeRequest* request,
        node::v12::WorkerProbeResponse* response, google::protobuf::Closure* done
    ) override;
    void
    CancelExecution(google::protobuf::RpcController*, const execution::v12::CancelExecutionRequest*, execution::v12::ExecutionControlResponse*, google::protobuf::Closure*)
        override;
    void
    QueryExecutionState(google::protobuf::RpcController*, const execution::v12::QueryExecutionStateRequest*, execution::v12::ExecutionStateResponse*, google::protobuf::Closure*)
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
