#include "TaskControlRpc.h"

#include <utility>

#include <brpc/closure_guard.h>

#include "TaskCoordinator.h"
#include "infra/protocol/ExecutionV4Codec.h"
#include "infra/protocol/TaskInvocationRpcSupport.h"
namespace dcp {
TaskControlRpc::TaskControlRpc(TaskCoordinator& tasks, std::string controlInstanceId, std::size_t maxInputBytes)
    : m_tasks(tasks)
    , m_controlInstanceId(std::move(controlInstanceId))
    , m_maxInputBytes(maxInputBytes)
{
}

void TaskControlRpc::InvokeChild(
    google::protobuf::RpcController* controller, const execution::v4::ExecuteRequest* request,
    task::v4::InvokeChildResponse* response, google::protobuf::Closure* done
)
{
    task_rpc::HandleChild(
        controller, request, response, done, m_controlInstanceId, m_maxInputBytes, {},
        [this](
            execution_contract::ExecutionInvocation invocation, TaskTimePoint deadline,
            execution_contract::ChildDone completion
        ) { m_tasks.InvokeChild(std::move(invocation), deadline, std::move(completion)); }
    );
}

void TaskControlRpc::AuthorizeExecution(
    google::protobuf::RpcController* controller, const task::v4::AuthorizeExecutionRequest* request,
    task::v4::AuthorizeExecutionResponse* response, google::protobuf::Closure* done
)
{
    task_rpc::AuthorizeTask(
        controller, request, response, done, m_controlInstanceId, m_maxInputBytes,
        [this](execution_contract::ExecutionInvocation& metadata, std::size_t inputBytes) {
            return m_tasks.AuthorizeExecution(metadata, inputBytes);
        }
    );
}
void TaskControlRpc::ReportExecutionState(
    google::protobuf::RpcController*, const execution::v4::ExecutionStateReport* request,
    execution::v4::ExecutionControlResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);
    response->set_protocol_version(4);
    const auto state = request ? protocol::v4::ReadExecutionState(request->state()) : std::nullopt;
    if (!state || request->protocol_version() != 4 || request->expected_instance_id() != m_controlInstanceId) {
        return;
    }
    response->set_accepted(m_tasks.ReportExecutionState(*state));
}

void TaskControlRpc::CancelChild(
    google::protobuf::RpcController*, const task::v4::CancelChildRequest* request,
    execution::v4::ExecutionControlResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);
    response->set_protocol_version(4);
    const auto scope = request ? protocol::v4::ReadScope(request->caller_scope()) : std::nullopt;
    if (!scope || request->protocol_version() != 4 || request->expected_instance_id() != m_controlInstanceId) {
        return;
    }
    response->set_accepted(m_tasks.CancelChild(*scope, request->child_request_id()));
}
}  // namespace dcp
