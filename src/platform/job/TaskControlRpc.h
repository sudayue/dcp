#ifndef DCP_PLATFORM_JOB_TASK_CONTROL_RPC_H
#define DCP_PLATFORM_JOB_TASK_CONTROL_RPC_H

#include <cstddef>
#include <string>

#include "platform/job/TaskInvocationRpcSupport.h"
#include "task_control_v4.pb.h"

namespace dcp {
class TaskCoordinator;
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
    void ReportExecutionState(
        google::protobuf::RpcController* controller, const execution::v4::ExecutionStateReport* request,
        execution::v4::ExecutionControlResponse* response, google::protobuf::Closure* done
    ) override;
    void CancelChild(
        google::protobuf::RpcController* controller, const task::v4::CancelChildRequest* request,
        execution::v4::ExecutionControlResponse* response, google::protobuf::Closure* done
    ) override;

    TaskCoordinator& m_tasks;
    std::string m_controlInstanceId;
    task_rpc::TaskInvocationRpcSupport m_invocationRpc;
};
}  // namespace dcp
#endif
