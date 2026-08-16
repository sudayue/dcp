/**
 * @file PluginClient.cpp
 * @brief Worker 到 Plugin 进程的唯一 RPC Client 实现
 */

#include "PluginClient.h"

#include <algorithm>
#include <utility>

#include <brpc/channel.h>
#include <brpc/controller.h>

#include "Log/Log.h"
#include "Protocol/StructJson.h"
#include "plugin_runtime.pb.h"
#include "plugin_runtime_v2.pb.h"

namespace dcp {

namespace {
constexpr char kBrpcProtocol[] = "baidu_std";
}  // namespace

struct PluginClient::ChannelEntry
{
    brpc::Channel channel;
    std::unique_ptr<dcp::plugin::v1::PluginRuntimeService_Stub> stub;
};

PluginClient::PluginClient(PluginClientOptions options) : m_options(std::move(options))
{
    m_options.connectTimeoutMs = std::max(1, m_options.connectTimeoutMs);
    m_options.rpcTimeoutMs = std::max(1, m_options.rpcTimeoutMs);
    m_options.maxRetry = std::max(0, m_options.maxRetry);
}

PluginClient::~PluginClient() = default;

PluginProbeResult PluginClient::Probe(const std::string& endpoint)
{
    brpc::Channel channel;
    brpc::ChannelOptions channelOptions;
    channelOptions.protocol = kBrpcProtocol;
    channelOptions.connect_timeout_ms = static_cast<int>(m_options.handshakeTimeout.count());
    channelOptions.timeout_ms = static_cast<int>(m_options.handshakeTimeout.count());
    channelOptions.max_retry = 0;
    if (channel.Init(endpoint.c_str(), &channelOptions) != 0) {
        return {false, {}, {}, "无法连接到插件端点: " + endpoint};
    }

    dcp::plugin::v2::PluginRuntimeV2Service_Stub stub(&channel);
    dcp::plugin::v2::ProbeRequest request;
    dcp::plugin::v2::ProbeResponse response;
    brpc::Controller controller;
    controller.set_max_retry(0);
    controller.set_timeout_ms(static_cast<int>(m_options.handshakeTimeout.count()));
    stub.Probe(&controller, &request, &response, nullptr);
    if (controller.Failed()) {
        return {false, {}, {}, "Probe RPC 失败: " + controller.ErrorText()};
    }

    PluginProbeResult result;
    result.transportSucceeded = true;
    result.plugin.key.id = response.plugin().id();
    result.plugin.key.subtype = response.plugin().subtype();
    result.plugin.name = response.plugin().name();
    switch (response.plugin().type()) {
        case dcp::common::v2::Plugin::MODEL:
            result.plugin.key.type = PluginType::kModel;
            break;
        case dcp::common::v2::Plugin::HOST:
            result.plugin.key.type = PluginType::kHost;
            break;
        case dcp::common::v2::Plugin::UNSPECIFIED:
        default:
            result.message = "Probe 返回的 Plugin type 无效";
            return result;
    }
    result.instanceId = response.instance_id();
    if (!IsValidPluginKey(result.plugin.key) || result.plugin.name.empty() || result.instanceId.empty()) {
        result.message = "Probe 返回的 Plugin 身份字段非法";
    }
    return result;
}

HandshakeResult PluginClient::Handshake(const worker::RegisterPluginCommand& command)
{
    brpc::Channel channel;
    brpc::ChannelOptions channelOptions;
    channelOptions.protocol = kBrpcProtocol;
    channelOptions.connect_timeout_ms = static_cast<int>(m_options.handshakeTimeout.count());
    channelOptions.timeout_ms = static_cast<int>(m_options.handshakeTimeout.count());

    if (channel.Init(command.rpcEndpoint.c_str(), &channelOptions) != 0) {
        return {false, "无法连接到插件端点: " + command.rpcEndpoint};
    }

    dcp::plugin::v1::PluginRuntimeService_Stub stub(&channel);
    brpc::Controller controller;

    dcp::plugin::v1::PluginHandshakeRequest request;
    request.set_protocol_version(command.protocolVersion);
    request.set_expected_instance_id(command.instanceId);
    request.set_expected_contract_digest(command.descriptor.contractDigest);

    dcp::plugin::v1::PluginHandshakeResponse response;
    stub.Handshake(&controller, &request, &response, nullptr);

    if (controller.Failed()) {
        return {false, "Handshake RPC 失败: " + controller.ErrorText()};
    }
    if (response.status().code() != dcp::v1::OPERATION_CODE_OK) {
        return {false, "Handshake 被拒绝: " + response.status().message()};
    }
    if (response.instance_id() != command.instanceId) {
        return {false, "Handshake instance_id 不匹配"};
    }
    if (!command.descriptor.contractDigest.empty() && response.contract_digest() != command.descriptor.contractDigest) {
        return {false, "Handshake contract_digest 不匹配"};
    }
    return {true, {}};
}

PluginCalculationResult PluginClient::Calculate(const worker::PluginTarget& target, std::string_view payloadJson)
{
    auto channelEntry = GetOrCreateChannel(target.rpcEndpoint);
    if (!channelEntry) {
        return {PluginRpcStatus::kTransportFailure, {}, "无法连接到插件端点: " + target.rpcEndpoint};
    }

    brpc::Controller controller;
    controller.set_max_retry(m_options.maxRetry);

    dcp::plugin::v1::CalculateExecutionRequest request;
    request.set_instance_id(target.instanceId);
    request.set_payload_json(std::string(payloadJson));

    dcp::plugin::v1::CalculateExecutionResponse response;
    channelEntry->stub->CalculateExecution(&controller, &request, &response, nullptr);

    if (controller.Failed()) {
        return {PluginRpcStatus::kTransportFailure, {}, controller.ErrorText()};
    }
    if (response.status().code() != dcp::v1::OPERATION_CODE_OK) {
        return {PluginRpcStatus::kRejected, {}, response.status().message()};
    }

    std::string resultJson;
    if (response.has_result()) {
        resultJson = StructToJsonString(response.result());
    }
    return {PluginRpcStatus::kSucceeded, std::move(resultJson), {}};
}

PluginStartResult PluginClient::Start(const worker::PluginTarget& target, std::string_view executionId,
                                      std::string_view payloadJson)
{
    auto channelEntry = GetOrCreateChannel(target.rpcEndpoint);
    if (!channelEntry) {
        return {false, "无法连接到插件端点: " + target.rpcEndpoint, {}, false};
    }

    brpc::Controller controller;
    controller.set_max_retry(m_options.maxRetry);

    dcp::plugin::v1::StartExecutionRequest request;
    request.set_job_id(std::string(executionId));
    request.set_instance_id(target.instanceId);
    request.set_payload_json(std::string(payloadJson));

    dcp::plugin::v1::StartExecutionResponse response;
    channelEntry->stub->StartExecution(&controller, &request, &response, nullptr);

    if (controller.Failed()) {
        return {false, controller.ErrorText(), {}, false};
    }
    const bool accepted = response.status().code() == dcp::v1::OPERATION_CODE_OK;
    return {true, {}, response.status().message(), accepted};
}

PluginQueryResult PluginClient::Query(const worker::PluginTarget& target, std::string_view executionId)
{
    auto channelEntry = GetOrCreateChannel(target.rpcEndpoint);
    if (!channelEntry) {
        PluginQueryResult failed;
        failed.rpcErrorMessage = "无法连接到插件端点: " + target.rpcEndpoint;
        return failed;
    }

    brpc::Controller controller;
    controller.set_max_retry(m_options.maxRetry);

    dcp::plugin::v1::GetExecutionRequest request;
    request.set_job_id(std::string(executionId));
    request.set_instance_id(target.instanceId);

    dcp::plugin::v1::GetExecutionResponse response;
    channelEntry->stub->GetExecution(&controller, &request, &response, nullptr);

    if (controller.Failed()) {
        PluginQueryResult failed;
        failed.rpcErrorMessage = controller.ErrorText();
        return failed;
    }

    PluginQueryResult result;
    result.rpcSucceeded = true;
    result.found = response.status().code() == dcp::v1::OPERATION_CODE_OK;
    result.jobId = response.job_id();
    result.state = static_cast<int>(response.state());
    result.progressPercent = response.progress_percent();
    if (response.has_result()) {
        result.resultJson = StructToJsonString(response.result());
    }
    result.errorMessage = response.status().message();
    return result;
}

bool PluginClient::Healthy(const worker::RuntimeToken& target)
{
    auto channelEntry = GetOrCreateChannel(target.rpcEndpoint);
    if (!channelEntry) {
        return false;
    }

    brpc::Controller controller;
    controller.set_max_retry(0);
    controller.set_timeout_ms(static_cast<int>(m_options.healthTimeout.count()));

    dcp::plugin::v1::PluginHealthCheckRequest request;
    dcp::plugin::v1::PluginHealthCheckResponse response;
    channelEntry->stub->HealthCheck(&controller, &request, &response, nullptr);

    return !controller.Failed() && response.status().code() == dcp::v1::OPERATION_CODE_OK;
}

bool PluginClient::RemoveChannel(std::string_view endpoint)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_channels.erase(std::string(endpoint)) != 0;
}

void PluginClient::ClearChannels()
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    m_channels.clear();
}

std::shared_ptr<PluginClient::ChannelEntry> PluginClient::GetOrCreateChannel(const std::string& endpoint)
{
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        const auto iterator = m_channels.find(endpoint);
        if (iterator != m_channels.end()) {
            return iterator->second;
        }
    }

    auto entry = std::make_shared<ChannelEntry>();
    brpc::ChannelOptions channelOptions;
    channelOptions.protocol = kBrpcProtocol;
    channelOptions.connect_timeout_ms = m_options.connectTimeoutMs;
    channelOptions.timeout_ms = m_options.rpcTimeoutMs;

    if (entry->channel.Init(endpoint.c_str(), &channelOptions) != 0) {
        ERRLOG("PluginClient 无法初始化 Channel: endpoint=%s", endpoint.c_str());
        return nullptr;
    }
    entry->stub = std::make_unique<dcp::plugin::v1::PluginRuntimeService_Stub>(&entry->channel);

    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto [iterator, inserted] = m_channels.emplace(endpoint, entry);
    return iterator->second;
}

}  // namespace dcp
