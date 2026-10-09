#include "PluginInvocationRpc.h"

#include <utility>

#include <brpc/closure_guard.h>

#include "NodeExecutionService.h"
#include "infra/protocol/ExecutionV4Codec.h"

namespace dcp {
namespace {
using execution_contract::ExecutionInvocation;

task_rpc::TaskInvocationRpcSupport::Ports BindTaskInvocation(
    NodeExecutionService& tasks, execution_contract::ChildInvokePort invoke
)
{
    task_rpc::TaskInvocationRpcSupport::Ports ports;
    ports.validateCaller = [&tasks](const execution_contract::TaskScope& scope) { return tasks.ValidateCaller(scope); };
    ports.authorizeExecution = [&tasks](ExecutionInvocation& metadata, std::size_t inputBytes) {
        return tasks.AuthorizeExecution(metadata, inputBytes);
    };
    ports.invokeChild = std::move(invoke);
    return ports;
}
}  // namespace

PluginInvocationRpc::PluginInvocationRpc(
    NodeExecutionService& tasks, std::string nodeInstanceId, execution_contract::ChildInvokePort invoke,
    std::size_t maxInputBytes, std::function<bool(const execution_contract::TaskScope&, const std::string&)> cancelChild
)
    : m_tasks(tasks)
    , m_nodeInstanceId(std::move(nodeInstanceId))
    , m_invocationRpc(m_nodeInstanceId, maxInputBytes, BindTaskInvocation(tasks, std::move(invoke)))
    , m_cancelChild(std::move(cancelChild))
{
}

void PluginInvocationRpc::InvokeChild(
    google::protobuf::RpcController* controller, const execution::v4::ExecuteRequest* request,
    task::v4::InvokeChildResponse* response, google::protobuf::Closure* done
)
{
    m_invocationRpc.InvokeChild(controller, request, response, done);
}

void PluginInvocationRpc::AuthorizeExecution(
    google::protobuf::RpcController* controller, const task::v4::AuthorizeExecutionRequest* request,
    task::v4::AuthorizeExecutionResponse* response, google::protobuf::Closure* done
)
{
    m_invocationRpc.AuthorizeExecution(controller, request, response, done);
}

void PluginInvocationRpc::ReportExecutionState(
    google::protobuf::RpcController*, const execution::v4::ExecutionStateReport* request,
    execution::v4::ExecutionControlResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);
    response->set_protocol_version(4);
    const auto state = request ? protocol::v4::ReadExecutionState(request->state()) : std::nullopt;
    if (!state || request->protocol_version() != 4 || request->expected_instance_id() != m_nodeInstanceId) {
        return;
    }
    response->set_accepted(m_tasks.ReportExecutionState(*state));
}

void PluginInvocationRpc::CancelChild(
    google::protobuf::RpcController*, const task::v4::CancelChildRequest* request,
    execution::v4::ExecutionControlResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);
    response->set_protocol_version(4);
    const auto scope = request ? protocol::v4::ReadScope(request->caller_scope()) : std::nullopt;
    if (!scope || request->protocol_version() != 4 || request->expected_instance_id() != m_nodeInstanceId ||
        m_tasks.ValidateCaller(*scope) || !m_cancelChild) {
        return;
    }
    response->set_accepted(m_cancelChild(*scope, request->child_request_id()));
}

}  // namespace dcp
