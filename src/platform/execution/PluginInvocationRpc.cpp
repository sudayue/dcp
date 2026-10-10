#include "PluginInvocationRpc.h"

#include <utility>

#include <brpc/closure_guard.h>

#include "NodeExecutionService.h"
#include "infra/identity/Uuid.h"
#include "transport/ExecutionV5Codec.h"

namespace dcp {
namespace {
using execution_contract::ExecutionInvocation;

task_rpc::TaskInvocationRpcSupport::Ports BindTaskInvocation(
    NodeExecutionService& tasks, execution_contract::ChildInvokePort invoke
)
{
    task_rpc::TaskInvocationRpcSupport::Ports ports;
    ports.validateCaller = [&tasks](ExecutionInvocation& invocation) { return tasks.PrepareChild(invocation); };
    ports.authorizeExecution = [&tasks](ExecutionInvocation& metadata, std::size_t inputBytes) {
        return tasks.AuthorizeExecution(metadata, inputBytes);
    };
    ports.invokeChild = std::move(invoke);
    return ports;
}
}  // namespace

PluginInvocationRpc::PluginInvocationRpc(
    NodeExecutionService& tasks, std::string nodeInstanceId, execution_contract::ChildInvokePort invoke,
    std::size_t maxInputBytes, std::function<bool(const std::string&, const std::string&)> cancelChild
)
    : m_tasks(tasks)
    , m_nodeInstanceId(std::move(nodeInstanceId))
    , m_invocationRpc(m_nodeInstanceId, maxInputBytes, BindTaskInvocation(tasks, std::move(invoke)))
    , m_cancelChild(std::move(cancelChild))
{
}

void PluginInvocationRpc::InvokeChild(
    google::protobuf::RpcController* controller, const task::v5::InvokeChildRequest* request,
    task::v5::InvokeChildResponse* response, google::protobuf::Closure* done
)
{
    m_invocationRpc.InvokeChild(controller, request, response, done);
}

void PluginInvocationRpc::AuthorizeExecution(
    google::protobuf::RpcController* controller, const task::v5::AuthorizeExecutionRequest* request,
    task::v5::AuthorizeExecutionResponse* response, google::protobuf::Closure* done
)
{
    m_invocationRpc.AuthorizeExecution(controller, request, response, done);
}

void PluginInvocationRpc::ReportExecutionState(
    google::protobuf::RpcController*, const execution::v5::ExecutionStateReport* request,
    execution::v5::ExecutionControlResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);
    response->set_protocol_version(5);
    const auto state = request ? protocol::v5::ReadExecutionState(request->state()) : std::nullopt;
    if (!state || !IsValidUuid(request->reporter_instance_id()) || request->protocol_version() != 5 ||
        request->expected_instance_id() != m_nodeInstanceId) {
        return;
    }
    response->set_accepted(m_tasks.ReportExecutionState(*state, request->reporter_instance_id()));
}

void PluginInvocationRpc::CancelChild(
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
        request->expected_instance_id() != m_nodeInstanceId ||
        m_tasks.ValidateCaller(*taskId, request->requester_instance_id()) || !m_cancelChild) {
        return;
    }
    response->set_accepted(m_cancelChild(*taskId, request->child_request_id()));
}

}  // namespace dcp
