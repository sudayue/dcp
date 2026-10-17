/** @file NodeExecutionRpc.h
 * @brief v11 节点探测、任务发布及正文流边界。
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

#include "contracts/ExecutionCall.h"
#include "node_execution_v11.pb.h"
#include "task_lifecycle.pb.h"
#include "transport/TaskStream.h"

namespace brpc {
class Server;
}
namespace dcp {
class NodeExecutionService;
class NodeExecutionRpc final : public node::v11::NodeExecutionService, public execution::v11::ExecutionControlService
{
public:
    /** @brief 注册本适配对象的功能服务，Server 不接管对象所有权。 */
    bool RegisterServices(brpc::Server& server);
    /** @brief 借用 NodeExecutionService；调用方先关闭接纳并排空服务，再销毁适配器及业务服务。 */
    NodeExecutionRpc(
        dcp::NodeExecutionService& tasks, std::string nodeInstanceId, std::size_t maxInputSize = 16 * 1024 * 1024
    );
    void
    PublishTask(google::protobuf::RpcController*, const task::v11::TaskAssignment*, task::v11::BoundTaskResponse*, google::protobuf::Closure*)
        override;
    /** @brief combined 与分布式复用同一绑定发布；输入所有权保留到订阅方接管或取消。 */
    void PublishLocal(
        execution_contract::ExecutionAssignment metadata, payload::Payload input,
        std::chrono::steady_clock::time_point deadline, TaskStream& streams, TaskPayloadReceiverFactory receiveResult,
        TaskDone done
    );
    /** @brief 本机中转发布使用冻结合同；保留任务到两端通信尾部，交付不推导算法退出。
     * @return 已绑定合同或领取/握手失败；成功后由调用方 BindContract 并确认握手。
     */
    std::variant<TaskStreamContract, TaskReport> PublishRelay(
        execution_contract::ExecutionAssignment metadata, TaskRelay::Session& relay, TaskStreamContract contract
    );
    std::optional<std::chrono::steady_clock::time_point> ConnectInput(
        const std::string& taskId, const std::string& pluginInstanceId, brpc::Controller& controller
    );
    void CloseStreams();
    bool WaitStreamsDrained(std::chrono::milliseconds timeout);
    void WorkerProbe(
        google::protobuf::RpcController* controller, const node::v11::WorkerProbeRequest* request,
        node::v11::WorkerProbeResponse* response, google::protobuf::Closure* done
    ) override;
    void SetReady(bool ready) noexcept;
    void
    CancelExecution(google::protobuf::RpcController*, const execution::v11::CancelExecutionRequest*, execution::v11::ExecutionControlResponse*, google::protobuf::Closure*)
        override;
    void
    QueryExecutionState(google::protobuf::RpcController*, const execution::v11::QueryExecutionStateRequest*, execution::v11::ExecutionStateResponse*, google::protobuf::Closure*)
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
    std::size_t m_maxInputSize;
    std::atomic<bool> m_ready{false};
};
}  // namespace dcp

#endif  // DCP_PLATFORM_EXECUTION_NODE_EXECUTION_RPC_H
