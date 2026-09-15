/**
 * @file PluginRegistrationV2Rpc.cpp
 * @brief Worker Plugin v2 注册与心跳 RPC Adapter 实现
 */

#include "PluginRegistrationV2Rpc.h"

#include <utility>

#include <brpc/closure_guard.h>
#include <bthread/mutex.h>

#include "Identity/Uuid.h"
#include "Net/Endpoint.h"

namespace dcp {
/** @brief endpoint 白名单以不可变快照发布，锁仅保护快照指针 */
struct PluginRegistrationV2Rpc::EndpointPolicy
{
    std::shared_ptr<const std::vector<std::string>> allowedHosts;
    bthread::Mutex mutex;
};
PluginRegistrationV2Rpc::~PluginRegistrationV2Rpc() = default;

namespace {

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
    : m_pluginService(pluginService),
      m_registration(pluginService, std::move(probe)),
      m_endpointPolicy(std::make_unique<EndpointPolicy>())
{
}

void PluginRegistrationV2Rpc::SetAllowedEndpointHosts(std::vector<std::string> allowedHosts)
{
    auto snapshot = std::make_shared<const std::vector<std::string>>(std::move(allowedHosts));
    std::lock_guard<bthread::Mutex> lock(m_endpointPolicy->mutex);
    m_endpointPolicy->allowedHosts = std::move(snapshot);
}

std::shared_ptr<const std::vector<std::string>> PluginRegistrationV2Rpc::AllowedEndpointHostsSnapshot() const
{
    // 未配置白名单时返回静态空表：IsPluginEndpointAllowed 对空表放行，与原默认语义一致
    static const std::shared_ptr<const std::vector<std::string>> kEmptySnapshot =
        std::make_shared<const std::vector<std::string>>();
    std::lock_guard<bthread::Mutex> lock(m_endpointPolicy->mutex);
    return m_endpointPolicy->allowedHosts != nullptr ? m_endpointPolicy->allowedHosts : kEmptySnapshot;
}

void PluginRegistrationV2Rpc::RegisterPlugin(google::protobuf::RpcController* controller,
                                             const dcp::worker::v2::RegisterPluginRequest* request,
                                             dcp::worker::v2::RegisterPluginResponse* response,
                                             google::protobuf::Closure* done)
{
    brpc::ClosureGuard doneGuard(done);
    (void)controller;

    std::string validationError;
    const auto command = ValidateAndBuild(*request, &validationError);
    if (!command) {
        response->set_success(false);
        response->set_message(validationError);
        return;
    }
    const auto result = m_registration.Register(*command);
    response->set_success(result.accepted);
    response->set_message(result.message);
}

void PluginRegistrationV2Rpc::PluginHeartbeat(google::protobuf::RpcController* controller,
                                              const dcp::worker::v2::PluginHeartbeatRequest* request,
                                              dcp::worker::v2::PluginHeartbeatResponse* response,
                                              google::protobuf::Closure* done)
{
    brpc::ClosureGuard doneGuard(done);
    (void)controller;
    if (!IsValidUuid(request->instance_id()) || !net::IsValidAdvertisedEndpoint(request->endpoint()) ||
        !net::IsAdvertisedEndpointAllowed(request->endpoint(), *AllowedEndpointHostsSnapshot())) {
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
    if (!net::IsValidAdvertisedEndpoint(request.endpoint())) {
        *error = "endpoint 格式无效";
        return std::nullopt;
    }
    if (!net::IsAdvertisedEndpointAllowed(request.endpoint(), *AllowedEndpointHostsSnapshot())) {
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
    command.identity.key = {*type, request.plugin().subtype(), request.plugin().id()};
    command.identity.name = request.plugin().name();
    command.instanceId = request.instance_id();
    command.rpcEndpoint = request.endpoint();
    if (!IsValidPluginKey(command.identity.key) || command.identity.name.empty()) {
        *error = "Plugin 身份字段非法";
        return std::nullopt;
    }
    return command;
}

}  // namespace dcp
