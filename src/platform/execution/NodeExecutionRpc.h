/** @file NodeExecutionRpc.h
 * @brief v6 节点探测与拥有业务字节的异步执行边界。
 */
#ifndef DCP_PLATFORM_EXECUTION_NODE_EXECUTION_RPC_H
#define DCP_PLATFORM_EXECUTION_NODE_EXECUTION_RPC_H

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>

#include "node_execution_v6.pb.h"

namespace dcp {
class NodeExecutionService;
class NodeExecutionRpc final : public node::v6::NodeExecutionService
{
public:
    /** @brief 借用 NodeExecutionService；调用方先关闭接纳并排空服务，再销毁适配器及业务服务。 */
    NodeExecutionRpc(
        dcp::NodeExecutionService& tasks, std::string nodeInstanceId, std::size_t maxInputBytes = 16 * 1024 * 1024
    );
    void WorkerProbe(
        google::protobuf::RpcController* controller, const node::v6::WorkerProbeRequest* request,
        node::v6::WorkerProbeResponse* response, google::protobuf::Closure* done
    ) override;
    void Execute(
        google::protobuf::RpcController* controller, const execution::v6::ExecuteRequest* request,
        execution::v6::ExecuteResponse* response, google::protobuf::Closure* done
    ) override;
    void SetReady(bool ready) noexcept;
    void
    CancelExecution(google::protobuf::RpcController*, const execution::v6::ExecutionControlRequest*, execution::v6::ExecutionControlResponse*, google::protobuf::Closure*)
        override;
    void
    QueryExecutionState(google::protobuf::RpcController*, const execution::v6::ExecutionControlRequest*, execution::v6::ExecutionStateResponse*, google::protobuf::Closure*)
        override;

private:
    dcp::NodeExecutionService& m_tasks;
    std::string m_nodeInstanceId;
    std::uint32_t m_capacity;
    std::size_t m_maxInputBytes;
    std::atomic<bool> m_ready{false};
};
}  // namespace dcp

#endif  // DCP_PLATFORM_EXECUTION_NODE_EXECUTION_RPC_H
