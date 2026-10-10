#ifndef DCP_PLATFORM_JOB_TASK_CONTROL_RPC_H
#define DCP_PLATFORM_JOB_TASK_CONTROL_RPC_H

#include <cstddef>
#include <string>

#include "platform/job/TaskInvocationRpcSupport.h"
#include "task_control_v7.pb.h"

namespace dcp {
class TaskCoordinator;
class TaskControlRpc final : public task::v7::TaskControlService
{
public:
    TaskControlRpc(TaskCoordinator& tasks, std::string controlInstanceId, std::size_t maxInputBytes);
    void AuthorizeExecution(
        google::protobuf::RpcController* controller, const task::v7::AuthorizeExecutionRequest* request,
        task::v7::AuthorizeExecutionResponse* response, google::protobuf::Closure* done
    ) override;
    void InvokeChild(
        google::protobuf::RpcController* controller, const task::v7::InvokeChildRequest* request,
        task::v7::InvokeChildResponse* response, google::protobuf::Closure* done
    ) override;

private:
    void ReportExecutionState(
        google::protobuf::RpcController* controller, const execution::v7::ExecutionStateReport* request,
        execution::v7::ExecutionControlResponse* response, google::protobuf::Closure* done
    ) override;
    void CancelChild(
        google::protobuf::RpcController* controller, const task::v7::CancelChildRequest* request,
        execution::v7::ExecutionControlResponse* response, google::protobuf::Closure* done
    ) override;

    TaskCoordinator& m_tasks;
    std::string m_controlInstanceId;
    task_rpc::TaskInvocationRpcSupport m_invocationRpc;
};
}  // namespace dcp
#endif
