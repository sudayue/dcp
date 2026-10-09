
#include "ExecutionControlClient.h"

#include <stdexcept>
#include <utility>

#include <brpc/channel.h>
#include <brpc/controller.h>

#include "ExecutionV4Codec.h"
#include "infra/net/Endpoint.h"
#include "node_execution_v4.pb.h"
#include "plugin_runtime_v4.pb.h"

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
        return scope.nodeInstanceId;
    }
};
ExecutionControlClient::ExecutionControlClient(
    std::string endpoint, ExecutionControlDestination destination, int timeoutMs
)
    : m_impl(std::make_unique<Impl>())
{
    net::RequireFixed("执行状态端点", endpoint);
    if (destination != ExecutionControlDestination::kPlugin && destination != ExecutionControlDestination::kNode) {
        throw std::invalid_argument("执行控制客户端目的地必须为节点或插件");
    }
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

}  // namespace dcp
