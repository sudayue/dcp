#ifndef DCP_PLATFORM_JOB_TASK_CONTROL_RPC_H
#define DCP_PLATFORM_JOB_TASK_CONTROL_RPC_H
#include <string>

#include "contracts/ChildInvocation.h"
#include "task_v4.pb.h"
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
#endif
