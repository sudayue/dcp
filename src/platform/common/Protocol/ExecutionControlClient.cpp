#include "ExecutionControlClient.h"

#include <stdexcept>
#include <utility>

#include <brpc/channel.h>
#include <brpc/controller.h>

#include "ExecutionV4Codec.h"
#include "Net/Endpoint.h"
#include "node_execution_v4.pb.h"
#include "plugin_runtime_v4.pb.h"
#include "task_v4.pb.h"

namespace dcp {
struct ExecutionControlClient::Impl
{
    brpc::Channel channel;
    ExecutionControlDestination destination;
    std::string Expected(const execution_contract::TaskScope& scope) const
    {
        if (destination == ExecutionControlDestination::kPlugin) {
            return scope.pluginInstanceId;
        }
        if (destination == ExecutionControlDestination::kControl) {
            return scope.controlInstanceId;
        }
        return scope.nodeInstanceId;
    }
};
ExecutionControlClient::ExecutionControlClient(
    std::string endpoint, ExecutionControlDestination destination, int timeoutMs
)
    : m_impl(std::make_unique<Impl>())
{
    net::RequireFixed("执行状态端点", endpoint);
    if (timeoutMs <= 0) {
        throw std::invalid_argument("执行状态RPC超时必须为正数");
    }
    m_impl->destination = destination;
    brpc::ChannelOptions options;
    options.timeout_ms = timeoutMs;
    options.connect_timeout_ms = timeoutMs;
    options.max_retry = 0;
    options.backup_request_ms = -1;
    if (m_impl->channel.Init(endpoint.c_str(), &options) != 0) {
        throw std::runtime_error("执行状态通道初始化失败");
    }
}
ExecutionControlClient::~ExecutionControlClient() = default;

std::optional<execution_contract::ExecutionState> ExecutionControlClient::Query(
    const execution_contract::TaskScope& scope
) const
{
    execution::v4::ExecutionControlRequest request;
    protocol::v4::WriteScope(scope, request.mutable_scope());
    request.set_protocol_version(4);
    request.set_expected_instance_id(m_impl->Expected(scope));
    execution::v4::ExecutionStateResponse response;
    brpc::Controller controller;
    if (m_impl->destination == ExecutionControlDestination::kPlugin) {
        plugin::v4::PluginRuntimeService_Stub stub(&m_impl->channel);
        stub.QueryExecutionState(&controller, &request, &response, nullptr);
    } else if (m_impl->destination == ExecutionControlDestination::kNode) {
        node::v4::NodeExecutionService_Stub stub(&m_impl->channel);
        stub.QueryExecutionState(&controller, &request, &response, nullptr);
    } else {
        return std::nullopt;
    }
    if (controller.Failed() || response.protocol_version() != 4 || !response.known()) {
        return std::nullopt;
    }
    auto state = protocol::v4::ReadExecutionState(response.state());
    if (!state || !(state->scope == scope)) {
        return std::nullopt;
    }
    return state;
}

bool ExecutionControlClient::Cancel(
    const execution_contract::TaskScope& scope, execution_contract::ExecutionCode reason
) const
{
    execution::v4::ExecutionControlRequest request;
    protocol::v4::WriteScope(scope, request.mutable_scope());
    request.set_protocol_version(4);
    request.set_expected_instance_id(m_impl->Expected(scope));
    request.set_reason(protocol::v4::WriteExecutionCode(reason));
    execution::v4::ExecutionControlResponse response;
    brpc::Controller controller;
    if (m_impl->destination == ExecutionControlDestination::kPlugin) {
        plugin::v4::PluginRuntimeService_Stub stub(&m_impl->channel);
        stub.CancelExecution(&controller, &request, &response, nullptr);
    } else if (m_impl->destination == ExecutionControlDestination::kNode) {
        node::v4::NodeExecutionService_Stub stub(&m_impl->channel);
        stub.CancelExecution(&controller, &request, &response, nullptr);
    } else {
        return false;
    }
    return !controller.Failed() && response.protocol_version() == 4 && response.accepted();
}

bool ExecutionControlClient::Report(const execution_contract::ExecutionState& state) const
{
    execution::v4::ExecutionStateReport request;
    protocol::v4::WriteExecutionState(state, request.mutable_state());
    request.set_protocol_version(4);
    request.set_expected_instance_id(m_impl->Expected(state.scope));
    execution::v4::ExecutionControlResponse response;
    brpc::Controller controller;
    if (m_impl->destination == ExecutionControlDestination::kControl) {
        task::v4::TaskControlService_Stub stub(&m_impl->channel);
        stub.ReportExecutionState(&controller, &request, &response, nullptr);
    } else if (m_impl->destination == ExecutionControlDestination::kLocalTask) {
        task::v4::TaskInvocationService_Stub stub(&m_impl->channel);
        stub.ReportExecutionState(&controller, &request, &response, nullptr);
    } else {
        return false;
    }
    return !controller.Failed() && response.protocol_version() == 4 && response.accepted();
}

bool ExecutionControlClient::CancelChild(const execution_contract::TaskScope& caller, const std::string& requestId)
    const
{
    task::v4::CancelChildRequest request;
    protocol::v4::WriteScope(caller, request.mutable_caller_scope());
    request.set_child_request_id(requestId);
    request.set_expected_instance_id(m_impl->Expected(caller));
    request.set_protocol_version(4);
    execution::v4::ExecutionControlResponse response;
    brpc::Controller controller;
    if (m_impl->destination == ExecutionControlDestination::kControl) {
        task::v4::TaskControlService_Stub stub(&m_impl->channel);
        stub.CancelChild(&controller, &request, &response, nullptr);
    } else if (m_impl->destination == ExecutionControlDestination::kLocalTask) {
        task::v4::TaskInvocationService_Stub stub(&m_impl->channel);
        stub.CancelChild(&controller, &request, &response, nullptr);
    } else {
        return false;
    }
    return !controller.Failed() && response.protocol_version() == 4 && response.accepted();
}
}  // namespace dcp
