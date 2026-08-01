/**
 * @file PluginRegistrationRpc.cpp
 * @brief Worker Plugin 注册 RPC Adapter 实现
 */

#include "PluginRegistrationRpc.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <optional>
#include <string>
#include <vector>

#include <arpa/inet.h>
#include <brpc/closure_guard.h>

#include "Identity/Uuid.h"
#include "Log/Log.h"
#include "Protocol/PluginDescriptorValidation.h"
#include "Protocol/ProtocolValidation.h"

namespace dcp {

namespace {

void WriteStatus(dcp::v1::OperationCode code, const std::string& message, dcp::v1::OperationStatus* status)
{
    status->set_code(code);
    status->set_message(message);
}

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
        struct in6_addr address6 {};
        if (inet_pton(AF_INET6, inner.c_str(), &address6) != 1) {
            return false;
        }
        return !IN6_IS_ADDR_UNSPECIFIED(&address6);
    }
    struct in_addr address4 {};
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
    struct in_addr hostAddress {};
    struct in_addr networkAddress {};
    if (inet_pton(AF_INET, host.c_str(), &hostAddress) != 1 ||
        inet_pton(AF_INET, network.c_str(), &networkAddress) != 1) {
        return false;
    }
    const uint32_t mask = prefixLength == 0 ? 0 : htonl(~((1u << (32 - prefixLength)) - 1));
    return (hostAddress.s_addr & mask) == (networkAddress.s_addr & mask);
}

}  // namespace

PluginRegistrationRpc::PluginRegistrationRpc(PluginService& pluginService, std::int64_t leaseTtlMs)
    : m_pluginService(pluginService), m_leaseTtlMs(leaseTtlMs)
{
}

void PluginRegistrationRpc::SetAllowedEndpointHosts(std::vector<std::string> allowedHosts)
{
    m_allowedEndpointHosts = std::move(allowedHosts);
}

void PluginRegistrationRpc::RegisterPlugin(google::protobuf::RpcController* controller,
                                           const dcp::worker::v1::RegisterPluginRequest* request,
                                           dcp::worker::v1::RegisterPluginResponse* response,
                                           google::protobuf::Closure* done)
{
    brpc::ClosureGuard doneGuard(done);
    (void)controller;

    if (request->instance_id().empty() || !IsValidUuid(request->instance_id())) {
        WriteStatus(dcp::v1::OPERATION_CODE_INVALID_ARGUMENT, "instance_id 必须是有效 UUID",
                    response->mutable_status());
        return;
    }
    if (request->rpc_endpoint().empty()) {
        WriteStatus(dcp::v1::OPERATION_CODE_INVALID_ARGUMENT, "rpc_endpoint 不能为空",
                    response->mutable_status());
        return;
    }
    if (!ExtractEndpointPort(request->rpc_endpoint()).has_value()) {
        WriteStatus(dcp::v1::OPERATION_CODE_INVALID_ARGUMENT, "rpc_endpoint 格式无效",
                    response->mutable_status());
        return;
    }
    if (request->protocol_version() != kPluginProtocolVersion) {
        WriteStatus(dcp::v1::OPERATION_CODE_INVALID_ARGUMENT, "protocol_version 不支持",
                    response->mutable_status());
        return;
    }
    if (!IsEndpointAllowed(request->rpc_endpoint())) {
        WriteStatus(dcp::v1::OPERATION_CODE_INVALID_ARGUMENT, "rpc_endpoint 不在允许范围内",
                    response->mutable_status());
        return;
    }

    std::string buildError;
    auto command = BuildCommand(*request, &buildError);
    if (!command.has_value()) {
        WriteStatus(dcp::v1::OPERATION_CODE_INVALID_ARGUMENT, buildError, response->mutable_status());
        return;
    }

    RegisterResult result = m_pluginService.Register(*command);
    if (result.IsSuccess()) {
        WriteStatus(dcp::v1::OPERATION_CODE_OK, result.message, response->mutable_status());
        response->set_lease_ttl_ms(static_cast<uint32_t>(m_leaseTtlMs));
        return;
    }
    const auto code = result.status == RegisterStatus::kConflict ? dcp::v1::OPERATION_CODE_ALREADY_EXISTS
                                                                  : dcp::v1::OPERATION_CODE_INVALID_ARGUMENT;
    WriteStatus(code, result.message, response->mutable_status());
}

void PluginRegistrationRpc::RenewLease(google::protobuf::RpcController* controller,
                                       const dcp::worker::v1::RenewLeaseRequest* request,
                                       dcp::worker::v1::RenewLeaseResponse* response,
                                       google::protobuf::Closure* done)
{
    brpc::ClosureGuard doneGuard(done);
    (void)controller;

    if (request->instance_id().empty() || !IsValidUuid(request->instance_id())) {
        WriteStatus(dcp::v1::OPERATION_CODE_INVALID_ARGUMENT, "instance_id 必须是有效 UUID",
                    response->mutable_status());
        return;
    }
    const bool renewed = m_pluginService.Renew(request->instance_id());
    if (renewed) {
        WriteStatus(dcp::v1::OPERATION_CODE_OK, "续租成功", response->mutable_status());
        response->set_lease_ttl_ms(static_cast<uint32_t>(m_leaseTtlMs));
    } else {
        WriteStatus(dcp::v1::OPERATION_CODE_NOT_FOUND, "实例不存在或租约已过期", response->mutable_status());
    }
}

void PluginRegistrationRpc::UnregisterPlugin(google::protobuf::RpcController* controller,
                                             const dcp::worker::v1::UnregisterPluginRequest* request,
                                             dcp::worker::v1::UnregisterPluginResponse* response,
                                             google::protobuf::Closure* done)
{
    brpc::ClosureGuard doneGuard(done);
    (void)controller;

    if (request->instance_id().empty() || !IsValidUuid(request->instance_id())) {
        WriteStatus(dcp::v1::OPERATION_CODE_INVALID_ARGUMENT, "instance_id 必须是有效 UUID",
                    response->mutable_status());
        return;
    }
    const bool unregistered = m_pluginService.Unregister(request->instance_id());
    if (unregistered) {
        WriteStatus(dcp::v1::OPERATION_CODE_OK, "注销成功", response->mutable_status());
    } else {
        WriteStatus(dcp::v1::OPERATION_CODE_NOT_FOUND, "实例不存在", response->mutable_status());
    }
}

bool PluginRegistrationRpc::IsEndpointAllowed(const std::string& endpoint) const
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
    if (m_allowedEndpointHosts.empty()) {
        return true;
    }
    for (const auto& rule : m_allowedEndpointHosts) {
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

std::optional<worker::RegisterPluginCommand> PluginRegistrationRpc::BuildCommand(
    const dcp::worker::v1::RegisterPluginRequest& request, std::string* error) const
{
    worker::RegisterPluginCommand command;
    command.instanceId = request.instance_id();
    command.rpcEndpoint = request.rpc_endpoint();
    command.processId = request.process_id();
    command.protocolVersion = request.protocol_version();

    if (request.has_plugin_descriptor()) {
        const auto& descriptorProto = request.plugin_descriptor();
        command.descriptor.pluginId = descriptorProto.plugin_id();
        if (descriptorProto.type() == dcp::v1::PLUGIN_TYPE_HOST) {
            command.descriptor.kind = worker::PluginKind::kHost;
            for (const auto& capability : descriptorProto.host().capabilities()) {
                command.descriptor.capabilities.push_back(capability);
            }
        } else if (descriptorProto.type() == dcp::v1::PLUGIN_TYPE_MODEL) {
            command.descriptor.kind = worker::PluginKind::kModel;
            if (descriptorProto.has_model()) {
                command.descriptor.modelInfoJson = descriptorProto.model().model_info_json();
                if (!descriptorProto.model().algorithm().empty()) {
                    command.descriptor.capabilities.push_back(descriptorProto.model().algorithm());
                }
            }
        } else {
            *error = "plugin_type 无效";
            return std::nullopt;
        }
        command.descriptor.contractDigest = descriptorProto.contract_digest();
    } else {
        *error = "缺少 plugin_descriptor";
        return std::nullopt;
    }

    if (command.descriptor.contractDigest.empty() && !request.metadata_digest().empty()) {
        command.descriptor.contractDigest = request.metadata_digest();
    }

    if (command.descriptor.modelInfoJson.empty() && !request.model_info_json().empty()) {
        command.descriptor.modelInfoJson = request.model_info_json();
    }

    if (command.descriptor.pluginId <= 0) {
        *error = "plugin_id 必须为正数";
        return std::nullopt;
    }

    const std::string expectedRouteKey = PluginDirectory::BuildRouteKey(command.descriptor);
    if (!request.route_key().empty() && request.route_key() != expectedRouteKey) {
        *error = "route_key 与 plugin_descriptor 不一致";
        return std::nullopt;
    }

    return command;
}

}  // namespace dcp
