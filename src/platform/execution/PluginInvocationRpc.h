/** @brief 子调用本机验证与控制服务适配；传输对象不进入任务核心。 */
#ifndef DCP_PLATFORM_EXECUTION_PLUGIN_INVOCATION_RPC_H
#define DCP_PLATFORM_EXECUTION_PLUGIN_INVOCATION_RPC_H

#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <variant>

#include "contracts/ExecutionCall.h"
#include "contracts/ExecutionOutcome.h"
#include "contracts/ExecutionState.h"
#include "task_execution.pb.h"
#include "task_lifecycle.pb.h"
#include "transport/TaskStream.h"
#include "workflow.pb.h"

namespace brpc {
class Server;
}
namespace dcp {
class NodeExecutionService;

class PluginInvocationRpc final : public dcp::task::PluginTaskService,
                                  public dcp::workflow::WorkflowService,
                                  public dcp::execution::ExecutionReportService
{
public:
    /** @brief 注册功能服务，Server 不接管对象；combined 的共享功能由装配层统一注册。 */
    bool RegisterServices(brpc::Server& server, bool registerSharedTaskServices = true);
    /** @brief 按值准备父节点中转；本地返回已绑定合同，远端代理保留待选择请求。 */
    using PrepareChildStream = std::function<std::variant<TaskRelay::Dispatch, TaskReport>(TaskStreamChildRequest)>;
    PluginInvocationRpc(
        NodeExecutionService& tasks, std::string nodeInstanceId, std::size_t maxInputSize,
        std::function<bool(const std::string&, const std::string&)> cancelChild = {},
        PrepareChildStream prepareChildStream = {}
    );
    void
    ReportTaskResult(google::protobuf::RpcController*, const dcp::task::ReportTaskResultRequest*, dcp::execution::ExecutionControlResponse*, google::protobuf::Closure*)
        override;
    void
    QueryTaskDelivery(google::protobuf::RpcController*, const dcp::task::QueryTaskDeliveryRequest*, dcp::task::QueryTaskDeliveryResponse*, google::protobuf::Closure*)
        override;
    void ClaimExecution(
        google::protobuf::RpcController* controller, const dcp::task::TaskReference* request,
        dcp::task::BoundTaskResponse* response, google::protobuf::Closure* done
    ) override;
    void InvokeChildStream(
        google::protobuf::RpcController* controller, const dcp::workflow::ChildTaskHeader* request,
        dcp::workflow::ChildTaskResponse* response, google::protobuf::Closure* done
    ) override;
    void CloseStreams();
    bool WaitStreamsDrained(std::chrono::milliseconds timeout);

private:
    void ReportExecutionState(
        google::protobuf::RpcController* controller, const dcp::execution::ExecutionStateReport* request,
        dcp::execution::ExecutionControlResponse* response, google::protobuf::Closure* done
    ) override;
    void CancelChild(
        google::protobuf::RpcController* controller, const dcp::workflow::CancelChildRequest* request,
        dcp::execution::ExecutionControlResponse* response, google::protobuf::Closure* done
    ) override;

    NodeExecutionService& m_tasks;
    std::string m_nodeInstanceId;
    std::function<bool(const std::string&, const std::string&)> m_cancelChild;
    std::size_t m_maxInputSize;
    PrepareChildStream m_prepareChildStream;
    TaskRelay m_relay;
};

}  // namespace dcp
#endif
