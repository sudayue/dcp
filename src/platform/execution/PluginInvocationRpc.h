/** @brief 子调用本机验证与控制服务适配；传输对象不进入任务核心。 */
#ifndef DCP_PLATFORM_EXECUTION_PLUGIN_INVOCATION_RPC_H
#define DCP_PLATFORM_EXECUTION_PLUGIN_INVOCATION_RPC_H

#include <cstddef>
#include <functional>
#include <string>

#include "contracts/ChildInvocation.h"
#include "infra/protocol/TaskInvocationRpcSupport.h"
#include "task_v4.pb.h"

namespace dcp {
class NodeExecutionService;

class PluginInvocationRpc final : public task::v4::TaskInvocationService
{
public:
    PluginInvocationRpc(
        NodeExecutionService& tasks, std::string nodeInstanceId, execution_contract::ChildInvokePort invoke,
        std::size_t maxInputBytes,
        std::function<bool(const execution_contract::TaskScope&, const std::string&)> cancelChild = {}
    );
    void AuthorizeExecution(
        google::protobuf::RpcController* controller, const task::v4::AuthorizeExecutionRequest* request,
        task::v4::AuthorizeExecutionResponse* response, google::protobuf::Closure* done
    ) override;
    void InvokeChild(
        google::protobuf::RpcController* controller, const execution::v4::ExecuteRequest* request,
        task::v4::InvokeChildResponse* response, google::protobuf::Closure* done
    ) override;

private:
    void ReportExecutionState(
        google::protobuf::RpcController* controller, const execution::v4::ExecutionStateReport* request,
        execution::v4::ExecutionControlResponse* response, google::protobuf::Closure* done
    ) override;
    void CancelChild(
        google::protobuf::RpcController* controller, const task::v4::CancelChildRequest* request,
        execution::v4::ExecutionControlResponse* response, google::protobuf::Closure* done
    ) override;

    NodeExecutionService& m_tasks;
    std::string m_nodeInstanceId;
    task_rpc::TaskInvocationRpcSupport m_invocationRpc;
    std::function<bool(const execution_contract::TaskScope&, const std::string&)> m_cancelChild;
};

}  // namespace dcp
#endif
