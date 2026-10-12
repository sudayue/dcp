/** @file NodeExecutionRpc.h
 * @brief v9 节点探测、任务发布及正文流边界。
 */
#ifndef DCP_PLATFORM_EXECUTION_NODE_EXECUTION_RPC_H
#define DCP_PLATFORM_EXECUTION_NODE_EXECUTION_RPC_H

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>

#include <bthread/mutex.h>

#include "node_execution_v9.pb.h"
#include "transport/TaskStream.h"

namespace dcp {
class NodeExecutionService;
class NodeExecutionRpc final : public node::v9::NodeExecutionService
{
public:
    /** @brief 借用 NodeExecutionService；调用方先关闭接纳并排空服务，再销毁适配器及业务服务。 */
    NodeExecutionRpc(
        dcp::NodeExecutionService& tasks, std::string nodeInstanceId, std::size_t maxInputBytes = 16 * 1024 * 1024
    );
    void
    PublishTask(google::protobuf::RpcController*, const task_stream::v9::TaskStreamOpenRequest*, task_stream::v9::TaskStreamOpenResponse*, google::protobuf::Closure*)
        override;
    /** @brief combined 与分布式复用同一绑定发布；输入所有权保留到订阅方接管或取消。 */
    void PublishLocal(
        execution_contract::ExecutionAuthorization metadata, payload::Payload input,
        std::chrono::steady_clock::time_point deadline, TaskStream& streams, TaskPayloadReceiverFactory receiveResult,
        TaskDone done
    );
    std::optional<TaskReport> PublishRelay(
        execution_contract::ExecutionAuthorization metadata, std::chrono::steady_clock::time_point deadline,
        TaskRelay::Session& relay
    );
    bool ConnectInput(const std::string& taskId, const std::string& pluginInstanceId, brpc::Controller& controller);
    void CloseStreams();
    bool WaitStreamsDrained(std::chrono::milliseconds timeout);
    void WorkerProbe(
        google::protobuf::RpcController* controller, const node::v9::WorkerProbeRequest* request,
        node::v9::WorkerProbeResponse* response, google::protobuf::Closure* done
    ) override;
    void SetReady(bool ready) noexcept;
    void
    CancelExecution(google::protobuf::RpcController*, const execution::v9::ExecutionControlRequest*, execution::v9::ExecutionControlResponse*, google::protobuf::Closure*)
        override;
    void
    QueryExecutionState(google::protobuf::RpcController*, const execution::v9::ExecutionControlRequest*, execution::v9::ExecutionStateResponse*, google::protobuf::Closure*)
        override;

private:
    dcp::NodeExecutionService& m_tasks;
    struct Publication;
    bool Publish(const std::shared_ptr<Publication>& publication);
    void RemovePublication(const std::string& taskId, const std::shared_ptr<Publication>& publication);
    bthread::Mutex m_publicationMutex;
    std::map<std::string, std::shared_ptr<Publication>> m_publications;
    TaskRelay m_relay;
    std::string m_nodeInstanceId;
    std::uint32_t m_capacity;
    std::size_t m_maxInputBytes;
    std::atomic<bool> m_ready{false};
};
}  // namespace dcp

#endif  // DCP_PLATFORM_EXECUTION_NODE_EXECUTION_RPC_H
