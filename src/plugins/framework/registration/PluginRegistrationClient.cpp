/** @file PluginRegistrationClient.cpp
 * @brief v6 控制面字段和响应版本校验。
 */

#include "PluginRegistrationClient.h"

#include <exception>
#include <stdexcept>
#include <utility>

#include <brpc/channel.h>
#include <brpc/controller.h>

#include "infra/identity/Uuid.h"
#include "infra/net/Endpoint.h"
#include "plugin_registration_v6.pb.h"
#include "plugins/framework/PluginDefinition.h"
#include "transport/ExecutionV6Codec.h"

namespace dcp {
namespace {

bool InitChannel(const PluginRegistrationClientOptions& options, brpc::Channel& channel)
{
    brpc::ChannelOptions settings;
    settings.protocol = "baidu_std";
    settings.connect_timeout_ms = options.timeoutMs;
    settings.timeout_ms = options.timeoutMs;
    settings.max_retry = 0;
    return channel.Init(options.platformEndpoint.c_str(), &settings) == 0;
}

bool IsValidEndpoint(const std::string& endpoint)
{
    try {
        net::RequireFixed("Plugin endpoint", endpoint);
        return true;
    } catch (const std::exception&) {
        return false;
    }
}

}  // namespace

PluginRegistrationClient::PluginRegistrationClient(PluginRegistrationClientOptions options)
    : m_options(std::move(options))
{
    if (m_options.timeoutMs <= 0) {
        throw std::invalid_argument("插件注册 RPC 期限必须为正");
    }
    net::RequireFixed("Worker endpoint", m_options.platformEndpoint);
}

RegistrationAttempt PluginRegistrationClient::RegisterPlugin(
    const plugin::PluginDefinition& plugin, const std::string& endpoint, const std::string& instanceId,
    const std::string& instanceName, const PluginCapabilities& policy
) const
{
    if (plugin.Validate() || !IsValidEndpoint(endpoint) || !IsValidUuid(instanceId) || instanceName.empty() ||
        instanceName.size() > 128 || instanceName.find('\0') != std::string::npos) {
        return {false, false, "Plugin 注册请求字段非法"};
    }
    brpc::Channel channel;
    if (!InitChannel(m_options, channel)) {
        return {false, false, "初始化 Worker 注册 Channel 失败"};
    }
    node::v6::RegisterPluginRequest request;
    protocol::v6::WriteAdvertisement(
        plugin::PluginHostAdvertisement{plugin, policy.enabledOperations, policy.maxLiveSessions},
        request.mutable_plugin()
    );
    request.set_endpoint(endpoint);
    request.set_instance_id(instanceId);
    request.set_instance_name(instanceName);
    request.set_protocol_version(protocol::v6::kExecutionProtocolVersion);
    node::v6::RegisterPluginResponse response;
    brpc::Controller controller;
    controller.set_timeout_ms(m_options.timeoutMs);
    node::v6::PluginRegistrationService_Stub stub(&channel);
    stub.RegisterPlugin(&controller, &request, &response, nullptr);
    if (controller.Failed()) {
        return {false, false, controller.ErrorText()};
    }
    if (response.protocol_version() != protocol::v6::kExecutionProtocolVersion) {
        return {true, false, "Worker 注册响应协议版本不兼容"};
    }
    return {true, response.success(), response.message().substr(0, protocol::v6::kMaxMessageBytes)};
}

RegistrationAttempt PluginRegistrationClient::PluginHeartbeat(
    const std::string& endpoint, const std::string& instanceId
) const
{
    if (!IsValidEndpoint(endpoint) || !IsValidUuid(instanceId)) {
        return {false, false, "Plugin 续租请求字段非法"};
    }
    brpc::Channel channel;
    if (!InitChannel(m_options, channel)) {
        return {false, false, "初始化 Worker 续租 Channel 失败"};
    }
    node::v6::PluginHeartbeatRequest request;
    request.set_endpoint(endpoint);
    request.set_instance_id(instanceId);
    request.set_protocol_version(protocol::v6::kExecutionProtocolVersion);
    node::v6::PluginHeartbeatResponse response;
    brpc::Controller controller;
    controller.set_timeout_ms(m_options.timeoutMs);
    node::v6::PluginRegistrationService_Stub stub(&channel);
    stub.PluginHeartbeat(&controller, &request, &response, nullptr);
    if (controller.Failed()) {
        return {false, false, controller.ErrorText()};
    }
    if (response.protocol_version() != protocol::v6::kExecutionProtocolVersion) {
        return {true, false, "Worker 续租响应协议版本不兼容"};
    }
    return {true, response.registered(), {}};
}

}  // namespace dcp
