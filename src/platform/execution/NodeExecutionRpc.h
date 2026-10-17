/** @file NodeExecutionRpc.h
 * @brief v12 节点探测、任务发布及正文流边界。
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
#include <utility>

#include <bthread/mutex.h>

#include "NodeExecutionService.h"
#include "contracts/ExecutionCall.h"
#include "node_execution_v12.pb.h"
#include "task_lifecycle.pb.h"
#include "transport/TaskStream.h"

namespace brpc {
class Server;
class Channel;
}  // namespace brpc
namespace dcp {
class NodeExecutionService;
class NodeExecutionRpc final : public node::v12::NodeExecutionService, public execution::v12::ExecutionControlService
{
public:
    /** @brief 注册本适配对象的功能服务，Server 不接管对象所有权。 */
    bool RegisterServices(brpc::Server& server);
    /** @brief 借用 NodeExecutionService；调用方先关闭接纳并排空服务，再销毁适配器及业务服务。 */
    NodeExecutionRpc(
        dcp::NodeExecutionService& tasks, std::string nodeInstanceId, std::size_t maxInputSize = 16 * 1024 * 1024
    );
    void
    PublishTask(google::protobuf::RpcController*, const task::v12::TaskAssignment*, task::v12::BoundTaskResponse*, google::protobuf::Closure*)
        override;
    /** @brief 直接向准确插件实例交付任务，输入所有权覆盖完整通信尾部。 */
    void ExecuteLocal(
        BoundExecution execution, TaskStream& streams, TaskPayloadReceiverFactory receiveResult, TaskDone done
    );
    /** @brief 本机中转直接连接准确插件；成功后调用方冻结合同并确认上游握手。 */
    std::variant<TaskStreamContract, TaskReport> ExecuteRelay(
        execution_contract::ExecutionAssignment metadata, TaskRelay::Session& relay, TaskStreamContract contract
    );
    void CloseStreams();
    bool WaitStreamsDrained(std::chrono::milliseconds timeout);
    void WorkerProbe(
        google::protobuf::RpcController* controller, const node::v12::WorkerProbeRequest* request,
        node::v12::WorkerProbeResponse* response, google::protobuf::Closure* done
    ) override;
    void SetReady(bool ready) noexcept;
    void
    CancelExecution(google::protobuf::RpcController*, const execution::v12::CancelExecutionRequest*, execution::v12::ExecutionControlResponse*, google::protobuf::Closure*)
        override;
    void
    QueryExecutionState(google::protobuf::RpcController*, const execution::v12::QueryExecutionStateRequest*, execution::v12::ExecutionStateResponse*, google::protobuf::Closure*)
        override;

private:
    dcp::NodeExecutionService& m_tasks;
    std::shared_ptr<brpc::Channel> GetChannel(const std::string& endpoint, const std::string& instanceId);
    std::variant<TaskStreamContract, TaskReport> OpenTask(
        const std::shared_ptr<dcp::NodeExecutionService::Task>& task, TaskRelay::Session& relay,
        TaskStreamContract contract
    );
    bthread::Mutex m_channelMutex;
    // 同 endpoint 仅缓存最近使用的实例；旧 RPC 通过自己的 shared_ptr 保持旧 Channel。
    std::map<std::string, std::pair<std::string, std::shared_ptr<brpc::Channel>>> m_channels;
    TaskRelay m_relay;
    std::string m_nodeInstanceId;
    std::uint32_t m_capacity;
    std::size_t m_maxInputSize;
    std::atomic<bool> m_ready{false};
};
}  // namespace dcp

#endif  // DCP_PLATFORM_EXECUTION_NODE_EXECUTION_RPC_H
