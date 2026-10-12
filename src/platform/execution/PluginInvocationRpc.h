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
#include "task_v8.pb.h"
#include "transport/TaskStream.h"

namespace dcp {
class NodeExecutionService;

class PluginInvocationRpc final : public task::v8::TaskInvocationService
{
public:
    using PrepareChildStream = std::function<
        std::variant<TaskRelay::Dispatch, TaskReport>(execution_contract::ChildCallMetadata, TaskStreamContext&)>;
    PluginInvocationRpc(
        NodeExecutionService& tasks, std::string nodeInstanceId, execution_contract::ChildInvokePort invoke,
        std::size_t maxInputBytes, std::function<bool(const std::string&, const std::string&)> cancelChild = {},
        PrepareChildStream prepareChildStream = {}
    );
    void AuthorizeExecution(
        google::protobuf::RpcController* controller, const task::v8::AuthorizeExecutionRequest* request,
        task::v8::AuthorizeExecutionResponse* response, google::protobuf::Closure* done
    ) override;
    void InvokeChildStream(
        google::protobuf::RpcController* controller, const task_stream::v8::TaskStreamOpenRequest* request,
        task_stream::v8::TaskStreamOpenResponse* response, google::protobuf::Closure* done
    ) override;
    void CloseStreams();
    bool WaitStreamsDrained(std::chrono::milliseconds timeout);
    void InvokeChild(
        google::protobuf::RpcController* controller, const task::v8::InvokeChildRequest* request,
        task::v8::InvokeChildResponse* response, google::protobuf::Closure* done
    ) override;

private:
    void ReportExecutionState(
        google::protobuf::RpcController* controller, const execution::v8::ExecutionStateReport* request,
        execution::v8::ExecutionControlResponse* response, google::protobuf::Closure* done
    ) override;
    void CancelChild(
        google::protobuf::RpcController* controller, const task::v8::CancelChildRequest* request,
        execution::v8::ExecutionControlResponse* response, google::protobuf::Closure* done
    ) override;

    NodeExecutionService& m_tasks;
    std::string m_nodeInstanceId;
    task_rpc::TaskInvocationRpcSupport m_invocationRpc;
    std::function<bool(const std::string&, const std::string&)> m_cancelChild;
    std::size_t m_maxInputBytes;
    PrepareChildStream m_prepareChildStream;
    TaskRelay m_relay;
};

}  // namespace dcp
#endif
