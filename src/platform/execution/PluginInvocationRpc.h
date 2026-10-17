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
#include "task_execution.pb.h"
#include "task_lifecycle.pb.h"
#include "transport/TaskStream.h"
#include "workflow.pb.h"

namespace brpc {
class Server;
}
namespace dcp {
class NodeExecutionService;

class PluginInvocationRpc final : public task::v11::PluginTaskService,
                                  public workflow::v11::WorkflowService,
                                  public execution::v11::ExecutionReportService
{
public:
    /** @brief 注册功能服务，Server 不接管对象；combined 的共享功能由装配层统一注册。 */
    bool RegisterServices(brpc::Server& server, bool registerSharedTaskServices = true);
    /** @brief 按值准备父节点中转；本地返回已绑定合同，远端代理保留待选择请求。 */
    using PrepareChildStream = std::function<std::variant<TaskRelay::Dispatch, TaskReport>(TaskStreamChildRequest)>;
    using InputConnector = std::function<std::optional<
        std::chrono::steady_clock::time_point>(const std::string&, const std::string&, brpc::Controller&)>;
    PluginInvocationRpc(
        NodeExecutionService& tasks, std::string nodeInstanceId, std::size_t maxInputSize,
        std::function<bool(const std::string&, const std::string&)> cancelChild = {},
        PrepareChildStream prepareChildStream = {}, InputConnector connectInput = {}
    );
    void
    FetchTask(google::protobuf::RpcController*, const task::v11::FetchTaskRequest*, task::v11::FetchTaskResponse*, google::protobuf::Closure*)
        override;
    void
    QueryTaskOffer(google::protobuf::RpcController*, const task::v11::QueryTaskOfferRequest*, task::v11::FetchTaskResponse*, google::protobuf::Closure*)
        override;
    void
    FetchTaskStream(google::protobuf::RpcController*, const task::v11::TaskReference*, task::v11::BoundTaskResponse*, google::protobuf::Closure*)
        override;
    void
    ReportTaskResult(google::protobuf::RpcController*, const task::v11::ReportTaskResultRequest*, execution::v11::ExecutionControlResponse*, google::protobuf::Closure*)
        override;
    void
    QueryTaskDelivery(google::protobuf::RpcController*, const task::v11::QueryTaskDeliveryRequest*, task::v11::QueryTaskDeliveryResponse*, google::protobuf::Closure*)
        override;
    void ClaimExecution(
        google::protobuf::RpcController* controller, const task::v11::TaskReference* request,
        task::v11::BoundTaskResponse* response, google::protobuf::Closure* done
    ) override;
    void InvokeChildStream(
        google::protobuf::RpcController* controller, const workflow::v11::ChildTaskHeader* request,
        workflow::v11::ChildTaskResponse* response, google::protobuf::Closure* done
    ) override;
    void CloseStreams();
    bool WaitStreamsDrained(std::chrono::milliseconds timeout);

private:
    void ReportExecutionState(
        google::protobuf::RpcController* controller, const execution::v11::ExecutionStateReport* request,
        execution::v11::ExecutionControlResponse* response, google::protobuf::Closure* done
    ) override;
    void CancelChild(
        google::protobuf::RpcController* controller, const workflow::v11::CancelChildRequest* request,
        execution::v11::ExecutionControlResponse* response, google::protobuf::Closure* done
    ) override;

    NodeExecutionService& m_tasks;
    std::string m_nodeInstanceId;
    std::function<bool(const std::string&, const std::string&)> m_cancelChild;
    std::size_t m_maxInputSize;
    PrepareChildStream m_prepareChildStream;
    InputConnector m_connectInput;
    TaskRelay m_relay;
};

}  // namespace dcp
#endif
