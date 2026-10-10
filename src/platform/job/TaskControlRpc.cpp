#include "TaskControlRpc.h"

#include <utility>

#include <brpc/closure_guard.h>

#include "TaskCoordinator.h"
#include "infra/identity/Uuid.h"
#include "transport/ExecutionV5Codec.h"

namespace dcp {
namespace {
using execution_contract::ChildDone;
using execution_contract::ExecutionInvocation;

task_rpc::TaskInvocationRpcSupport::Ports BindTaskInvocation(TaskCoordinator& tasks)
{
    task_rpc::TaskInvocationRpcSupport::Ports ports;
    ports.authorizeExecution = [&tasks](ExecutionInvocation& metadata, std::size_t inputBytes) {
        return tasks.AuthorizeExecution(metadata, inputBytes);
    };
    ports.invokeChild = [&tasks](ExecutionInvocation invocation, TaskTimePoint deadline, ChildDone done) {
        tasks.InvokeChild(std::move(invocation), deadline, std::move(done));
    };
    return ports;
}
}  // namespace

TaskControlRpc::TaskControlRpc(TaskCoordinator& tasks, std::string controlInstanceId, std::size_t maxInputBytes)
    : m_tasks(tasks)
    , m_controlInstanceId(std::move(controlInstanceId))
    , m_invocationRpc(m_controlInstanceId, maxInputBytes, BindTaskInvocation(tasks))
{
}

void TaskControlRpc::InvokeChild(
    google::protobuf::RpcController* controller, const task::v5::InvokeChildRequest* request,
    task::v5::InvokeChildResponse* response, google::protobuf::Closure* done
)
{
    m_invocationRpc.InvokeChild(controller, request, response, done);
}

void TaskControlRpc::AuthorizeExecution(
    google::protobuf::RpcController* controller, const task::v5::AuthorizeExecutionRequest* request,
    task::v5::AuthorizeExecutionResponse* response, google::protobuf::Closure* done
)
{
    m_invocationRpc.AuthorizeExecution(controller, request, response, done);
}

void TaskControlRpc::ReportExecutionState(
    google::protobuf::RpcController*, const execution::v5::ExecutionStateReport* request,
    execution::v5::ExecutionControlResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);
    response->set_protocol_version(5);
    const auto state = request ? protocol::v5::ReadExecutionState(request->state()) : std::nullopt;
    if (!state || !IsValidUuid(request->reporter_instance_id()) || request->protocol_version() != 5 ||
        request->expected_instance_id() != m_controlInstanceId) {
        return;
    }
    response->set_accepted(m_tasks.ReportExecutionState(*state, request->reporter_instance_id()));
}

void TaskControlRpc::CancelChild(
    google::protobuf::RpcController*, const task::v5::CancelChildRequest* request,
    execution::v5::ExecutionControlResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);
    response->set_protocol_version(5);
    const auto taskId = request && IsValidUuid(request->caller_task_id())
                            ? std::optional<std::string>(request->caller_task_id())
                            : std::nullopt;
    if (!taskId || !IsValidUuid(request->requester_instance_id()) || request->protocol_version() != 5 ||
        request->expected_instance_id() != m_controlInstanceId) {
        return;
    }
    response->set_accepted(m_tasks.CancelChild(
        *taskId, request->child_request_id(), request->requester_instance_id(), request->caller_plugin_instance_id()
    ));
}
}  // namespace dcp
