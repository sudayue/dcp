#include "ExecutionControlClient.h"

#include <mutex>
#include <stdexcept>
#include <utility>

#include <brpc/channel.h>
#include <brpc/controller.h>

#include "dcp/ProtocolNamespaces.h"
#include "infra/log/Log.h"
#include "infra/net/Endpoint.h"
#include "task_lifecycle.pb.h"
#include "transport/ExecutionCodec.h"

namespace dcp {
ExecutionControlClient::ExecutionControlClient(std::string endpoint, int timeoutMs)
    : m_channel(std::make_unique<brpc::Channel>())
{
    net::RequireFixed("执行状态端点", endpoint);
    if (timeoutMs <= 0) {
        throw std::invalid_argument("执行状态RPC超时必须为正数");
    }
    brpc::ChannelOptions options;
    options.timeout_ms = timeoutMs;
    options.connect_timeout_ms = timeoutMs;
    options.max_retry = 0;
    options.backup_request_ms = -1;
    if (m_channel->Init(endpoint.c_str(), &options) != 0) {
        throw std::runtime_error("执行状态通道初始化失败");
    }
}
ExecutionControlClient::~ExecutionControlClient() = default;

std::shared_ptr<ExecutionControlClient> ExecutionControlChannels::Acquire(
    const std::string& endpoint, const std::string& instanceId, const std::function<bool()>& current
)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    const auto key = std::make_pair(endpoint, instanceId);
    if (!current()) {
        m_clients.erase(key);
        return std::make_shared<ExecutionControlClient>(endpoint);
    }
    const auto found = m_clients.find(key);
    if (found != m_clients.end()) {
        return found->second;
    }
    auto client = std::make_shared<ExecutionControlClient>(endpoint);
    m_clients.emplace(key, client);
    return client;
}
void ExecutionControlChannels::Retire(const std::string& endpoint, const std::string& instanceId)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_clients.erase({endpoint, instanceId});
}
std::size_t ExecutionControlChannels::ChannelCount() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_clients.size();
}

std::optional<execution_contract::ExecutionState> ExecutionControlClient::Query(
    const std::string& taskId, const std::string& expectedInstanceId
) const
{
    rpc::execution::QueryExecutionStateRequest request;
    request.set_task_id(taskId);

    request.set_expected_instance_id(expectedInstanceId);
    rpc::execution::ExecutionStateResponse response;
    brpc::Controller controller;
    rpc::execution::ExecutionControlService_Stub stub(m_channel.get());
    stub.QueryExecutionState(&controller, &request, &response, nullptr);
    if (controller.Failed()) {
        return std::nullopt;
    }
    auto result = protocol::ReadExecutionStateResponse(response, taskId);
    if (auto* state = std::get_if<execution_contract::ExecutionState>(&result)) {
        return std::move(*state);
    }
    if (const auto* error = std::get_if<std::string>(&result)) {
        WARNLOG("执行状态查询失败：taskId=%s，%s", taskId.c_str(), error->c_str());
    }
    return std::nullopt;
}

bool ExecutionControlClient::Cancel(
    const std::string& taskId, execution_contract::ExecutionCode reason, const std::string& expectedInstanceId
) const
{
    rpc::execution::CancelExecutionRequest request;
    request.set_task_id(taskId);

    request.set_expected_instance_id(expectedInstanceId);
    request.set_reason(protocol::WriteExecutionCode(reason));
    rpc::execution::ExecutionControlResponse response;
    brpc::Controller controller;
    rpc::execution::ExecutionControlService_Stub stub(m_channel.get());
    stub.CancelExecution(&controller, &request, &response, nullptr);
    return !controller.Failed() && response.accepted();
}

}  // namespace dcp
