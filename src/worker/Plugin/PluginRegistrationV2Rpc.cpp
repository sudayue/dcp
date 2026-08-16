/**
 * @file PluginRegistrationV2Rpc.cpp
 * @brief Worker Plugin v2 注册与心跳 RPC Adapter 实现
 */

#include "PluginRegistrationV2Rpc.h"

#include <utility>

#include <brpc/closure_guard.h>
#include <bthread/mutex.h>

#include "Identity/Uuid.h"
#include "PluginRegistrationRpc.h"

namespace dcp {
namespace {

bthread::Mutex& RegistrationSerializer()
{
    static bthread::Mutex mutex;
    return mutex;
}

std::optional<PluginType> ParsePluginType(dcp::common::v2::Plugin::Type type)
{
    switch (type) {
        case dcp::common::v2::Plugin::MODEL:
            return PluginType::kModel;
        case dcp::common::v2::Plugin::HOST:
            return PluginType::kHost;
        case dcp::common::v2::Plugin::UNSPECIFIED:
        default:
            return std::nullopt;
    }
}

}  // namespace

PluginRegistrationV2Rpc::PluginRegistrationV2Rpc(PluginService& pluginService, ProbeFunction probe)
    : m_pluginService(pluginService), m_probe(std::move(probe))
{
}

void PluginRegistrationV2Rpc::SetAllowedEndpointHosts(std::vector<std::string> allowedHosts)
{
    m_allowedEndpointHosts = std::move(allowedHosts);
}

void PluginRegistrationV2Rpc::RegisterPlugin(google::protobuf::RpcController* controller,
                                             const dcp::worker::v2::RegisterPluginRequest* request,
                                             dcp::worker::v2::RegisterPluginResponse* response,
                                             google::protobuf::Closure* done)
{
    brpc::ClosureGuard doneGuard(done);
    (void)controller;

    std::lock_guard<bthread::Mutex> registrationLock(RegistrationSerializer());
    std::string validationError;
    auto command = ValidateAndBuild(*request, &validationError);
    if (!command.has_value()) {
        response->set_success(false);
        response->set_message(validationError);
        return;
    }

    const PluginProbeResult probeResult = m_probe(command->rpcEndpoint);
    if (!probeResult.transportSucceeded || !probeResult.message.empty()) {
        response->set_success(false);
        response->set_message(probeResult.message.empty() ? "Probe 失败" : probeResult.message);
        return;
    }
    if (probeResult.instanceId != command->instanceId || probeResult.plugin.key != command->descriptor.identity.key ||
        probeResult.plugin.name != command->descriptor.identity.name) {
        response->set_success(false);
        response->set_message("Probe 返回身份与注册请求不一致");
        return;
    }

    const RegisterResult result = m_pluginService.ReplaceVerified(*command);
    response->set_success(result.IsSuccess());
    response->set_message(result.message);
}

void PluginRegistrationV2Rpc::PluginHeartbeat(google::protobuf::RpcController* controller,
                                              const dcp::worker::v2::PluginHeartbeatRequest* request,
                                              dcp::worker::v2::PluginHeartbeatResponse* response,
                                              google::protobuf::Closure* done)
{
    brpc::ClosureGuard doneGuard(done);
    (void)controller;
    if (!IsValidUuid(request->instance_id()) || !IsValidPluginEndpoint(request->endpoint()) ||
        !IsPluginEndpointAllowed(request->endpoint(), m_allowedEndpointHosts)) {
        response->set_registered(false);
        return;
    }
    response->set_registered(m_pluginService.Touch({request->endpoint(), request->instance_id()}));
}

std::optional<worker::RegisterPluginCommand> PluginRegistrationV2Rpc::ValidateAndBuild(
    const dcp::worker::v2::RegisterPluginRequest& request, std::string* error) const
{
    if (!IsValidUuid(request.instance_id())) {
        *error = "instance_id 必须是有效 UUID";
        return std::nullopt;
    }
    if (!IsValidPluginEndpoint(request.endpoint())) {
        *error = "endpoint 格式无效";
        return std::nullopt;
    }
    if (!IsPluginEndpointAllowed(request.endpoint(), m_allowedEndpointHosts)) {
        *error = "endpoint 不在允许范围内";
        return std::nullopt;
    }
    if (!request.has_plugin()) {
        *error = "缺少 Plugin 信息";
        return std::nullopt;
    }
    const auto type = ParsePluginType(request.plugin().type());
    if (!type.has_value()) {
        *error = "Plugin type 无效";
        return std::nullopt;
    }

    worker::RegisterPluginCommand command;
    command.descriptor.identity.key = {*type, request.plugin().subtype(), request.plugin().id()};
    command.descriptor.identity.name = request.plugin().name();
    command.instanceId = request.instance_id();
    command.rpcEndpoint = request.endpoint();
    if (!IsValidPluginKey(command.descriptor.identity.key) || command.descriptor.identity.name.empty()) {
        *error = "Plugin 身份字段非法";
        return std::nullopt;
    }
    return command;
}

}  // namespace dcp
