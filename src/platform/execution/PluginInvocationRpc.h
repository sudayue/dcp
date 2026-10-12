/** @brief 子调用本机验证与控制服务适配；传输对象不进入任务核心。 */
#ifndef DCP_PLATFORM_EXECUTION_PLUGIN_INVOCATION_RPC_H
#define DCP_PLATFORM_EXECUTION_PLUGIN_INVOCATION_RPC_H

#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <variant>

#include "contracts/ExecutionContract.h"
#include "platform/job/TaskInvocationRpcSupport.h"
#include "task_v9.pb.h"
#include "transport/TaskStream.h"

namespace dcp {
class NodeExecutionService;

class PluginInvocationRpc final : public task::v9::TaskInvocationService
{
public:
    using PrepareChildStream = std::function<
        std::variant<TaskRelay::Dispatch, TaskReport>(execution_contract::ChildCallMetadata, TaskStreamContext&)>;
    using InputConnector = std::function<bool(const std::string&, const std::string&, brpc::Controller&)>;
    PluginInvocationRpc(
        NodeExecutionService& tasks, std::string nodeInstanceId, std::size_t maxInputBytes,
        std::function<bool(const std::string&, const std::string&)> cancelChild = {},
        PrepareChildStream prepareChildStream = {}, InputConnector connectInput = {}
    );
    void
    FetchTask(google::protobuf::RpcController*, const task::v9::FetchTaskRequest*, task::v9::FetchTaskResponse*, google::protobuf::Closure*)
        override;
    void
    QueryTaskOffer(google::protobuf::RpcController*, const task::v9::FetchTaskRequest*, task::v9::FetchTaskResponse*, google::protobuf::Closure*)
        override;
    void
    FetchTaskStream(google::protobuf::RpcController*, const task_stream::v9::TaskStreamOpenRequest*, task_stream::v9::TaskStreamOpenResponse*, google::protobuf::Closure*)
        override;
    void
    ReportTaskResult(google::protobuf::RpcController*, const task::v9::ReportTaskResultRequest*, execution::v9::ExecutionControlResponse*, google::protobuf::Closure*)
        override;
    void
    QueryTaskDelivery(google::protobuf::RpcController*, const task::v9::QueryTaskDeliveryRequest*, task::v9::QueryTaskDeliveryResponse*, google::protobuf::Closure*)
        override;
    void AuthorizeExecution(
        google::protobuf::RpcController* controller, const task::v9::AuthorizeExecutionRequest* request,
        task::v9::AuthorizeExecutionResponse* response, google::protobuf::Closure* done
    ) override;
    void InvokeChildStream(
        google::protobuf::RpcController* controller, const task_stream::v9::TaskStreamOpenRequest* request,
        task_stream::v9::TaskStreamOpenResponse* response, google::protobuf::Closure* done
    ) override;
    void CloseStreams();
    bool WaitStreamsDrained(std::chrono::milliseconds timeout);

private:
    void ReportExecutionState(
        google::protobuf::RpcController* controller, const execution::v9::ExecutionStateReport* request,
        execution::v9::ExecutionControlResponse* response, google::protobuf::Closure* done
    ) override;
    void CancelChild(
        google::protobuf::RpcController* controller, const task::v9::CancelChildRequest* request,
        execution::v9::ExecutionControlResponse* response, google::protobuf::Closure* done
    ) override;

    NodeExecutionService& m_tasks;
    std::string m_nodeInstanceId;
    task_rpc::TaskInvocationRpcSupport m_invocationRpc;
    std::function<bool(const std::string&, const std::string&)> m_cancelChild;
    std::size_t m_maxInputBytes;
    PrepareChildStream m_prepareChildStream;
    InputConnector m_connectInput;
    TaskRelay m_relay;
};

}  // namespace dcp
#endif
