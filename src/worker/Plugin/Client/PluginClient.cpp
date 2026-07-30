/**
 * @file PluginClient.cpp
 * @brief PluginClient 实现
 */

#include "PluginClient.h"

#include <algorithm>
#include <cstdint>

#include <brpc/controller.h>

namespace dcp {
namespace {

constexpr char kBrpcProtocol[] = "baidu_std";

}  // namespace

PluginClient::PluginClient(PluginChannelPool& channelPool) : m_channelPool(channelPool) {}

PluginRpcResult PluginClient::Handshake(const PluginRoute& route, std::chrono::milliseconds timeout,
                                        dcp::plugin::v1::PluginHandshakeResponse* response)
{
    brpc::Channel channel;
    brpc::ChannelOptions options;
    options.protocol = kBrpcProtocol;
    options.connect_timeout_ms = static_cast<int>(std::max<std::int64_t>(1, timeout.count()));
    options.timeout_ms = options.connect_timeout_ms;
    options.max_retry = 0;
    if (channel.Init(route.advertisedEndpoint.c_str(), &options) != 0) {
        return {false, "无法连接 Plugin 实例"};
    }
    dcp::plugin::v1::PluginRuntimeService_Stub stub(&channel);
    dcp::plugin::v1::PluginHandshakeRequest request;
    request.set_protocol_version(route.protocolVersion);
    request.set_expected_route_key(route.routeKey);
    request.set_expected_instance_id(route.instanceId);
    request.set_expected_plugin_version(route.pluginVersion);
    request.set_expected_metadata_digest(route.metadataDigest);
    brpc::Controller controller;
    controller.set_timeout_ms(static_cast<int>(std::max<std::int64_t>(1, timeout.count())));
    stub.Handshake(&controller, &request, response, nullptr);
    return ControllerResult(controller);
}

PluginRpcResult PluginClient::CalculateExecution(const PluginRoute& route, const std::string& payloadJson,
                                                 dcp::plugin::v1::CalculateExecutionResponse* response)
{
    PluginRpcResult result;
    const auto channelEntry = GetChannel(route, &result);
    if (!channelEntry) {
        return result;
    }
    dcp::plugin::v1::CalculateExecutionRequest request;
    request.set_route_key(route.routeKey);
    request.set_instance_id(route.instanceId);
    request.set_payload_json(payloadJson);
    brpc::Controller controller;
    channelEntry->stub->CalculateExecution(&controller, &request, response, nullptr);
    return ControllerResult(controller);
}

PluginRpcResult PluginClient::StartExecution(const PluginRoute& route, const std::string& jobId,
                                             const std::string& payloadJson,
                                             dcp::plugin::v1::StartExecutionResponse* response)
{
    PluginRpcResult result;
    const auto channelEntry = GetChannel(route, &result);
    if (!channelEntry) {
        return result;
    }
    dcp::plugin::v1::StartExecutionRequest request;
    request.set_job_id(jobId);
    request.set_route_key(route.routeKey);
    request.set_instance_id(route.instanceId);
    request.set_payload_json(payloadJson);
    brpc::Controller controller;
    channelEntry->stub->StartExecution(&controller, &request, response, nullptr);
    return ControllerResult(controller);
}

PluginRpcResult PluginClient::GetExecution(const PluginRoute& route, const std::string& jobId,
                                           dcp::plugin::v1::GetExecutionResponse* response)
{
    PluginRpcResult result;
    const auto channelEntry = GetChannel(route, &result);
    if (!channelEntry) {
        return result;
    }
    dcp::plugin::v1::GetExecutionRequest request;
    request.set_job_id(jobId);
    request.set_route_key(route.routeKey);
    request.set_instance_id(route.instanceId);
    brpc::Controller controller;
    channelEntry->stub->GetExecution(&controller, &request, response, nullptr);
    return ControllerResult(controller);
}

PluginRpcResult PluginClient::HealthCheck(const PluginRoute& route, std::chrono::milliseconds timeout,
                                          dcp::plugin::v1::PluginHealthCheckResponse* response)
{
    PluginRpcResult result;
    const auto channelEntry = GetChannel(route, &result);
    if (!channelEntry) {
        return result;
    }
    dcp::plugin::v1::PluginHealthCheckRequest request;
    brpc::Controller controller;
    controller.set_timeout_ms(static_cast<int>(std::max<std::int64_t>(1, timeout.count())));
    channelEntry->stub->HealthCheck(&controller, &request, response, nullptr);
    return ControllerResult(controller);
}

std::shared_ptr<PluginChannelEntry> PluginClient::GetChannel(const PluginRoute& route, PluginRpcResult* result)
{
    auto channelEntry = m_channelPool.GetOrCreate(route);
    if (!channelEntry || !channelEntry->stub) {
        result->errorMessage = "无法连接 Plugin 实例";
        return nullptr;
    }
    return channelEntry;
}

PluginRpcResult PluginClient::ControllerResult(const brpc::Controller& controller)
{
    if (controller.Failed()) {
        return {false, controller.ErrorText()};
    }
    return {true, {}};
}

}  // namespace dcp
