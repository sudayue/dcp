
#include "ExecutionControlClient.h"

#include <map>
#include <mutex>
#include <stdexcept>
#include <utility>

#include <brpc/channel.h>
#include <brpc/controller.h>

#include "infra/net/Endpoint.h"
#include "node_execution_v9.pb.h"
#include "plugin_runtime_v9.pb.h"
#include "transport/ExecutionCodec.h"

namespace dcp {
struct ExecutionControlClient::Impl
{
    brpc::Channel channel;
    ExecutionControlDestination destination;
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

struct ExecutionControlChannels::Impl
{
    explicit Impl(ExecutionControlDestination target)
        : destination(target)
    {
    }
    const ExecutionControlDestination destination;
    std::mutex mutex;
    std::map<std::pair<std::string, std::string>, std::shared_ptr<ExecutionControlClient>> clients;
};
ExecutionControlChannels::ExecutionControlChannels(ExecutionControlDestination destination)
    : m_impl(std::make_unique<Impl>(destination))
{
}
ExecutionControlChannels::~ExecutionControlChannels() = default;
std::shared_ptr<ExecutionControlClient> ExecutionControlChannels::Acquire(
    const std::string& endpoint, const std::string& instanceId, const std::function<bool()>& current
)
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    const auto key = std::make_pair(endpoint, instanceId);
    if (!current()) {
        m_impl->clients.erase(key);
        return std::make_shared<ExecutionControlClient>(endpoint, m_impl->destination);
    }
    const auto found = m_impl->clients.find(key);
    if (found != m_impl->clients.end()) {
        return found->second;
    }
    auto client = std::make_shared<ExecutionControlClient>(endpoint, m_impl->destination);
    m_impl->clients.emplace(key, client);
    return client;
}
void ExecutionControlChannels::Retire(const std::string& endpoint, const std::string& instanceId)
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    m_impl->clients.erase({endpoint, instanceId});
}
std::size_t ExecutionControlChannels::ChannelCount() const
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    return m_impl->clients.size();
}

std::optional<execution_contract::ExecutionState> ExecutionControlClient::Query(
    const std::string& taskId, const std::string& expectedInstanceId
) const
{
    execution::v9::ExecutionControlRequest request;
    request.set_task_id(taskId);
    request.set_protocol_version(9);
    request.set_expected_instance_id(expectedInstanceId);
    execution::v9::ExecutionStateResponse response;
    brpc::Controller controller;
    if (m_impl->destination == ExecutionControlDestination::kPlugin) {
        plugin::v9::PluginRuntimeService_Stub stub(&m_impl->channel);
        stub.QueryExecutionState(&controller, &request, &response, nullptr);
    } else {
        node::v9::NodeExecutionService_Stub stub(&m_impl->channel);
        stub.QueryExecutionState(&controller, &request, &response, nullptr);
    }
    if (controller.Failed() || response.protocol_version() != 9 || !response.known()) {
        return std::nullopt;
    }
    auto state = protocol::v9::ReadExecutionState(response.state());
    if (!state || state->taskId != taskId) {
        return std::nullopt;
    }
    return state;
}

bool ExecutionControlClient::Cancel(
    const std::string& taskId, execution_contract::ExecutionCode reason, const std::string& expectedInstanceId
) const
{
    execution::v9::ExecutionControlRequest request;
    request.set_task_id(taskId);
    request.set_protocol_version(9);
    request.set_expected_instance_id(expectedInstanceId);
    request.set_reason(protocol::v9::WriteExecutionCode(reason));
    execution::v9::ExecutionControlResponse response;
    brpc::Controller controller;
    if (m_impl->destination == ExecutionControlDestination::kPlugin) {
        plugin::v9::PluginRuntimeService_Stub stub(&m_impl->channel);
        stub.CancelExecution(&controller, &request, &response, nullptr);
    } else {
        node::v9::NodeExecutionService_Stub stub(&m_impl->channel);
        stub.CancelExecution(&controller, &request, &response, nullptr);
    }
    return !controller.Failed() && response.protocol_version() == 9 && response.accepted();
}

}  // namespace dcp
