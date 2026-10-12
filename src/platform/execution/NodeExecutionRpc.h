/** @file NodeExecutionRpc.h
 * @brief v8 节点探测与拥有业务字节的异步执行边界。
 */
#ifndef DCP_PLATFORM_EXECUTION_NODE_EXECUTION_RPC_H
#define DCP_PLATFORM_EXECUTION_NODE_EXECUTION_RPC_H

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>

#include "node_execution_v8.pb.h"
#include "transport/TaskStream.h"

namespace dcp {
class NodeExecutionService;
class PluginClient;
class NodeExecutionRpc final : public node::v8::NodeExecutionService
{
public:
    /** @brief 借用 NodeExecutionService；调用方先关闭接纳并排空服务，再销毁适配器及业务服务。 */
    NodeExecutionRpc(
        dcp::NodeExecutionService& tasks, std::string nodeInstanceId, std::size_t maxInputBytes = 16 * 1024 * 1024
    );
    NodeExecutionRpc(
        dcp::NodeExecutionService& tasks, PluginClient& client, std::string nodeInstanceId, std::size_t maxInputBytes
    );
    void
    ExecuteStream(google::protobuf::RpcController*, const task_stream::v8::TaskStreamOpenRequest*, task_stream::v8::TaskStreamOpenResponse*, google::protobuf::Closure*)
        override;
    void CloseStreams();
    bool WaitStreamsDrained(std::chrono::milliseconds timeout);
    void WorkerProbe(
        google::protobuf::RpcController* controller, const node::v8::WorkerProbeRequest* request,
        node::v8::WorkerProbeResponse* response, google::protobuf::Closure* done
    ) override;
    void Execute(
        google::protobuf::RpcController* controller, const execution::v8::ExecuteRequest* request,
        execution::v8::ExecuteResponse* response, google::protobuf::Closure* done
    ) override;
    void SetReady(bool ready) noexcept;
    void
    CancelExecution(google::protobuf::RpcController*, const execution::v8::ExecutionControlRequest*, execution::v8::ExecutionControlResponse*, google::protobuf::Closure*)
        override;
    void
    QueryExecutionState(google::protobuf::RpcController*, const execution::v8::ExecutionControlRequest*, execution::v8::ExecutionStateResponse*, google::protobuf::Closure*)
        override;

private:
    dcp::NodeExecutionService& m_tasks;
    PluginClient* m_pluginClient = nullptr;
    TaskRelay m_relay;
    std::string m_nodeInstanceId;
    std::uint32_t m_capacity;
    std::size_t m_maxInputBytes;
    std::atomic<bool> m_ready{false};
};
}  // namespace dcp

#endif  // DCP_PLATFORM_EXECUTION_NODE_EXECUTION_RPC_H
