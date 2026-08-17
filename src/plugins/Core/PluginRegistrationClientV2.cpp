/**
 * @file PluginRegistrationClientV2.cpp
 * @brief Plugin 主动调用 Worker v2 注册控制面的窄客户端实现
 */

#include "PluginRegistrationClientV2.h"

#include <utility>

#include <brpc/channel.h>
#include <brpc/controller.h>

#include "plugin_registration_v2.pb.h"

namespace dcp {
namespace {

constexpr char kBrpcProtocol[] = "baidu_std";

bool InitChannel(const PluginRegistrationClientV2Options& clientOptions, brpc::Channel* channel)
{
    brpc::ChannelOptions channelOptions;
    channelOptions.protocol = kBrpcProtocol;
    channelOptions.connect_timeout_ms = clientOptions.timeoutMs;
    channelOptions.timeout_ms = clientOptions.timeoutMs;
    channelOptions.max_retry = 0;
    return channel->Init(clientOptions.workerEndpoint.c_str(), &channelOptions) == 0;
}

dcp::common::v2::Plugin::Type ToProtoType(PluginType type) noexcept
{
    switch (type) {
        case PluginType::kModel:
            return dcp::common::v2::Plugin::MODEL;
        case PluginType::kHost:
            return dcp::common::v2::Plugin::HOST;
    }
    return dcp::common::v2::Plugin::UNSPECIFIED;
}

}  // namespace

PluginRegistrationClientV2::PluginRegistrationClientV2(PluginRegistrationClientV2Options options)
    : m_options(std::move(options))
{
}

RegisterPluginAttempt PluginRegistrationClientV2::RegisterPlugin(const PluginInfo& plugin, const std::string& endpoint,
                                                                 const std::string& instanceId) const
{
    if (!IsValidPluginKey(plugin.key) || plugin.name.empty() || endpoint.empty() || instanceId.empty()) {
        return {false, false, "Plugin 注册请求字段非法"};
    }

    brpc::Channel channel;
    if (!InitChannel(m_options, &channel)) {
        return {false, false, "初始化 Worker 注册 Channel 失败"};
    }

    dcp::worker::v2::RegisterPluginRequest request;
    auto* protoPlugin = request.mutable_plugin();
    protoPlugin->set_id(plugin.key.id);
    protoPlugin->set_type(ToProtoType(plugin.key.type));
    protoPlugin->set_subtype(plugin.key.subtype);
    protoPlugin->set_name(plugin.name);
    request.set_endpoint(endpoint);
    request.set_instance_id(instanceId);

    dcp::worker::v2::RegisterPluginResponse response;
    brpc::Controller controller;
    controller.set_timeout_ms(m_options.timeoutMs);
    dcp::worker::v2::PluginRegistrationService_Stub stub(&channel);
    stub.RegisterPlugin(&controller, &request, &response, nullptr);
    if (controller.Failed()) {
        return {false, false, controller.ErrorText()};
    }
    return {true, response.success(), response.message()};
}

PluginHeartbeatAttempt PluginRegistrationClientV2::PluginHeartbeat(const std::string& endpoint,
                                                                   const std::string& instanceId) const
{
    if (endpoint.empty() || instanceId.empty()) {
        return {false, false, "Plugin Heartbeat 请求字段非法"};
    }

    brpc::Channel channel;
    if (!InitChannel(m_options, &channel)) {
        return {false, false, "初始化 Worker Heartbeat Channel 失败"};
    }

    dcp::worker::v2::PluginHeartbeatRequest request;
    request.set_endpoint(endpoint);
    request.set_instance_id(instanceId);
    dcp::worker::v2::PluginHeartbeatResponse response;
    brpc::Controller controller;
    controller.set_timeout_ms(m_options.timeoutMs);
    dcp::worker::v2::PluginRegistrationService_Stub stub(&channel);
    stub.PluginHeartbeat(&controller, &request, &response, nullptr);
    if (controller.Failed()) {
        return {false, false, controller.ErrorText()};
    }
    return {true, response.registered(), {}};
}

}  // namespace dcp
