/** @brief 子调用本机验证与控制服务适配；传输对象不进入任务核心。 */
#ifndef DCP_PLATFORM_RPC_TASK_TASK_INVOCATION_RPC_H
#define DCP_PLATFORM_RPC_TASK_TASK_INVOCATION_RPC_H

#include <string>

#include "common/Execution/ChildInvocation.h"
#include "task_v4.pb.h"

namespace dcp {
class TaskCoordinator;
class TaskService;

class TaskInvocationRpc final : public task::v4::TaskInvocationService
{
public:
    TaskInvocationRpc(
        TaskService& tasks, std::string nodeInstanceId, execution_contract::ChildInvokePort invoke,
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
    TaskService& m_tasks;
    void
    ReportExecutionState(google::protobuf::RpcController*, const execution::v4::ExecutionStateReport*, execution::v4::ExecutionControlResponse*, google::protobuf::Closure*)
        override;
    void
    CancelChild(google::protobuf::RpcController*, const task::v4::CancelChildRequest*, execution::v4::ExecutionControlResponse*, google::protobuf::Closure*)
        override;
    std::string m_nodeInstanceId;
    execution_contract::ChildInvokePort m_invoke;
    std::function<bool(const execution_contract::TaskScope&, const std::string&)> m_cancelChild;
    std::size_t m_maxInputBytes;
};

class TaskControlRpc final : public task::v4::TaskControlService
{
public:
    TaskControlRpc(TaskCoordinator& tasks, std::string controlInstanceId, std::size_t maxInputBytes);
    void AuthorizeExecution(
        google::protobuf::RpcController* controller, const task::v4::AuthorizeExecutionRequest* request,
        task::v4::AuthorizeExecutionResponse* response, google::protobuf::Closure* done
    ) override;
    void InvokeChild(
        google::protobuf::RpcController* controller, const execution::v4::ExecuteRequest* request,
        task::v4::InvokeChildResponse* response, google::protobuf::Closure* done
    ) override;

private:
    TaskCoordinator& m_tasks;
    void
    ReportExecutionState(google::protobuf::RpcController*, const execution::v4::ExecutionStateReport*, execution::v4::ExecutionControlResponse*, google::protobuf::Closure*)
        override;
    void
    CancelChild(google::protobuf::RpcController*, const task::v4::CancelChildRequest*, execution::v4::ExecutionControlResponse*, google::protobuf::Closure*)
        override;
    std::string m_controlInstanceId;
    std::size_t m_maxInputBytes;
};
}  // namespace dcp
#endif  // DCP_PLATFORM_RPC_TASK_TASK_INVOCATION_RPC_H
