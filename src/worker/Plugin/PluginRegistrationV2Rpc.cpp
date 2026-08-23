/**
 * @file PluginRegistrationV2Rpc.cpp
 * @brief Worker Plugin v2 注册与心跳 RPC Adapter 实现
 */

#include "PluginRegistrationV2Rpc.h"

#include <utility>

#include <brpc/closure_guard.h>
#include <bthread/mutex.h>

#include "Identity/Uuid.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <vector>

#include <arpa/inet.h>

namespace {
namespace endpoint_validation {

bool IsValidDnsHostname(const std::string& host)
{
    if (host.empty() || host.size() > 253) {
        return false;
    }
    std::size_t labelStart = 0;
    bool allNumeric = true;
    for (std::size_t i = 0; i <= host.size(); ++i) {
        if (i == host.size() || host[i] == '.') {
            const std::size_t labelLength = i - labelStart;
            if (labelLength == 0 || labelLength > 63) {
                return false;
            }
            labelStart = i + 1;
        } else if (std::isalnum(static_cast<unsigned char>(host[i])) || host[i] == '-') {
            if (!std::isdigit(static_cast<unsigned char>(host[i]))) {
                allNumeric = false;
            }
        } else {
            return false;
        }
    }
    return !allNumeric;
}

bool IsValidAdvertisedHost(const std::string& host)
{
    if (host.empty()) {
        return false;
    }
    if (!host.empty() && host.front() == '[' && host.back() == ']') {
        const std::string inner = host.substr(1, host.size() - 2);
        struct in6_addr address6{};
        if (inet_pton(AF_INET6, inner.c_str(), &address6) != 1) {
            return false;
        }
        return !IN6_IS_ADDR_UNSPECIFIED(&address6);
    }
    struct in_addr address4{};
    if (inet_pton(AF_INET, host.c_str(), &address4) == 1) {
        return address4.s_addr != INADDR_ANY;
    }
    return IsValidDnsHostname(host);
}

std::optional<int> ExtractEndpointPort(const std::string& endpoint)
{
    std::string host;
    std::string portStr;
    if (!endpoint.empty() && endpoint.front() == '[') {
        const auto closeBracket = endpoint.find(']');
        if (closeBracket == std::string::npos) {
            return std::nullopt;
        }
        host = endpoint.substr(0, closeBracket + 1);
        if (closeBracket + 1 >= endpoint.size() || endpoint[closeBracket + 1] != ':') {
            return std::nullopt;
        }
        portStr = endpoint.substr(closeBracket + 2);
    } else {
        const auto lastColon = endpoint.rfind(':');
        if (lastColon == std::string::npos || lastColon == 0) {
            return std::nullopt;
        }
        host = endpoint.substr(0, lastColon);
        portStr = endpoint.substr(lastColon + 1);
    }
    if (portStr.empty() || !IsValidAdvertisedHost(host)) {
        return std::nullopt;
    }
    int port = 0;
    const auto [ptr, ec] = std::from_chars(portStr.data(), portStr.data() + portStr.size(), port);
    if (ec != std::errc{} || ptr != portStr.data() + portStr.size() || port < 1 || port > 65535) {
        return std::nullopt;
    }
    return port;
}

bool MatchesIpv4Cidr(const std::string& host, const std::string& rule)
{
    const auto slashPosition = rule.find('/');
    if (slashPosition == std::string::npos) {
        return false;
    }
    const std::string network = rule.substr(0, slashPosition);
    const std::string prefixStr = rule.substr(slashPosition + 1);
    int prefixLength = 0;
    const auto [ptr, ec] = std::from_chars(prefixStr.data(), prefixStr.data() + prefixStr.size(), prefixLength);
    if (ec != std::errc{} || ptr != prefixStr.data() + prefixStr.size() || prefixLength < 0 || prefixLength > 32) {
        return false;
    }
    struct in_addr hostAddress{};
    struct in_addr networkAddress{};
    if (inet_pton(AF_INET, host.c_str(), &hostAddress) != 1 ||
        inet_pton(AF_INET, network.c_str(), &networkAddress) != 1) {
        return false;
    }
    const uint32_t mask = prefixLength == 0 ? 0 : htonl(~((1u << (32 - prefixLength)) - 1));
    return (hostAddress.s_addr & mask) == (networkAddress.s_addr & mask);
}

bool IsValidPluginEndpoint(const std::string& endpoint)
{
    return ExtractEndpointPort(endpoint).has_value();
}

bool IsPluginEndpointAllowed(const std::string& endpoint, const std::vector<std::string>& allowedHosts)
{
    std::string host;
    if (!endpoint.empty() && endpoint.front() == '[') {
        const auto closeBracket = endpoint.find(']');
        if (closeBracket == std::string::npos) {
            return false;
        }
        host = endpoint.substr(1, closeBracket - 1);
    } else {
        const auto lastColon = endpoint.rfind(':');
        host = lastColon == std::string::npos ? endpoint : endpoint.substr(0, lastColon);
    }

    if (host == "0.0.0.0" || host == "::") {
        return false;
    }
    if (host == "127.0.0.1" || host == "localhost" || host == "::1") {
        return true;
    }
    if (allowedHosts.empty()) {
        return true;
    }
    for (const auto& rule : allowedHosts) {
        if (host == rule) {
            return true;
        }
        if (rule.find('/') != std::string::npos && MatchesIpv4Cidr(host, rule)) {
            return true;
        }
        if (!rule.empty() && rule.front() == '.' && host.size() > rule.size() &&
            host.compare(host.size() - rule.size(), rule.size(), rule) == 0) {
            return true;
        }
    }
    return false;
}

}  // namespace endpoint_validation
}  // namespace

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
    if (!IsValidUuid(request->instance_id()) || !endpoint_validation::IsValidPluginEndpoint(request->endpoint()) ||
        !endpoint_validation::IsPluginEndpointAllowed(request->endpoint(), *AllowedEndpointHostsSnapshot())) {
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
    if (!endpoint_validation::IsValidPluginEndpoint(request.endpoint())) {
        *error = "endpoint 格式无效";
        return std::nullopt;
    }
    if (!endpoint_validation::IsPluginEndpointAllowed(request.endpoint(), *AllowedEndpointHostsSnapshot())) {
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
