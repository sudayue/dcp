/** @brief 子调用本机验证与控制服务适配；传输对象不进入任务核心。 */
#ifndef DCP_PLATFORM_EXECUTION_PLUGIN_INVOCATION_RPC_H
#define DCP_PLATFORM_EXECUTION_PLUGIN_INVOCATION_RPC_H

#include <cstddef>
#include <functional>
#include <string>

#include "contracts/ChildInvocation.h"
#include "platform/job/TaskInvocationRpcSupport.h"
#include "task_v5.pb.h"

namespace dcp {
class NodeExecutionService;

class PluginInvocationRpc final : public task::v5::TaskInvocationService
{
public:
    PluginInvocationRpc(
        NodeExecutionService& tasks, std::string nodeInstanceId, execution_contract::ChildInvokePort invoke,
        std::size_t maxInputBytes, std::function<bool(const std::string&, const std::string&)> cancelChild = {}
    );
    void AuthorizeExecution(
        google::protobuf::RpcController* controller, const task::v5::AuthorizeExecutionRequest* request,
        task::v5::AuthorizeExecutionResponse* response, google::protobuf::Closure* done
    ) override;
    void InvokeChild(
        google::protobuf::RpcController* controller, const task::v5::InvokeChildRequest* request,
        task::v5::InvokeChildResponse* response, google::protobuf::Closure* done
    ) override;

private:
    void ReportExecutionState(
        google::protobuf::RpcController* controller, const execution::v5::ExecutionStateReport* request,
        execution::v5::ExecutionControlResponse* response, google::protobuf::Closure* done
    ) override;
    void CancelChild(
        google::protobuf::RpcController* controller, const task::v5::CancelChildRequest* request,
        execution::v5::ExecutionControlResponse* response, google::protobuf::Closure* done
    ) override;

    NodeExecutionService& m_tasks;
    std::string m_nodeInstanceId;
    task_rpc::TaskInvocationRpcSupport m_invocationRpc;
    std::function<bool(const std::string&, const std::string&)> m_cancelChild;
};

}  // namespace dcp
#endif
