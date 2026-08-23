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
    : m_pluginService(pluginService), m_probe(std::move(probe))
{
}

void PluginRegistrationV2Rpc::SetAllowedEndpointHosts(std::vector<std::string> allowedHosts)
{
    auto snapshot = std::make_shared<const std::vector<std::string>>(std::move(allowedHosts));
    std::lock_guard<bthread::Mutex> lock(m_hostsMutex);
    m_allowedEndpointHosts = std::move(snapshot);
}

std::shared_ptr<const std::vector<std::string>> PluginRegistrationV2Rpc::AllowedEndpointHostsSnapshot() const
{
    // 未配置白名单时返回静态空表：IsPluginEndpointAllowed 对空表放行，与原默认语义一致
    static const std::shared_ptr<const std::vector<std::string>> kEmptySnapshot =
        std::make_shared<const std::vector<std::string>>();
    std::lock_guard<bthread::Mutex> lock(m_hostsMutex);
    return m_allowedEndpointHosts != nullptr ? m_allowedEndpointHosts : kEmptySnapshot;
}

void PluginRegistrationV2Rpc::RegisterPlugin(google::protobuf::RpcController* controller,
                                             const dcp::worker::v2::RegisterPluginRequest* request,
                                             dcp::worker::v2::RegisterPluginResponse* response,
                                             google::protobuf::Closure* done)
{
    brpc::ClosureGuard doneGuard(done);
    (void)controller;

    worker::RegisterPluginCommand command;
    RegistrationTicket ticket = 0;
    {
        std::lock_guard<bthread::Mutex> registrationLock(m_registrationMutex);
        std::string validationError;
        auto commandOption = ValidateAndBuild(*request, &validationError);
        if (!commandOption.has_value()) {
            response->set_success(false);
            response->set_message(validationError);
            return;
        }
        command = std::move(*commandOption);
        ticket = ++m_registrationSeq;
        m_latestTicket[command.rpcEndpoint] = ticket;
    }
    const auto discardTicket = [this, &command, ticket]() {
        std::lock_guard<bthread::Mutex> registrationLock(m_registrationMutex);
        const auto ticketIterator = m_latestTicket.find(command.rpcEndpoint);
        if (ticketIterator != m_latestTicket.end() && ticketIterator->second == ticket) {
            m_latestTicket.erase(ticketIterator);
        }
    };

    // Probe 必须在锁外执行；期间新注册会给同一 endpoint 颁发更新 ticket。
    const PluginProbeResult probeResult = m_probe(command.rpcEndpoint);
    if (!probeResult.transportSucceeded || !probeResult.message.empty()) {
        response->set_success(false);
        response->set_message(probeResult.message.empty() ? "Probe 失败" : probeResult.message);
        discardTicket();
        return;
    }
    if (probeResult.instanceId != command.instanceId || probeResult.plugin.key != command.identity.key ||
        probeResult.plugin.name != command.identity.name) {
        response->set_success(false);
        response->set_message("Probe 返回身份与注册请求不一致");
        discardTicket();
        return;
    }

    {
        std::lock_guard<bthread::Mutex> registrationLock(m_registrationMutex);
        const auto ticketIterator = m_latestTicket.find(command.rpcEndpoint);
        if (ticketIterator == m_latestTicket.end() || ticketIterator->second != ticket) {
            response->set_success(false);
            response->set_message("注册请求已被更新的注册取代（stale/no-op）");
            return;
        }
        const RegisterResult result = m_pluginService.ReplaceVerified(command);
        m_latestTicket.erase(ticketIterator);
        response->set_success(result.IsSuccess());
        response->set_message(result.message);
    }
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
