/**
 * @file PluginRegistrationService.cpp
 * @brief Worker 侧 Plugin 注册与租约服务实现
 */

#include "PluginRegistrationService.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstdint>

#include <arpa/inet.h>
#include <brpc/closure_guard.h>

#include "Identity/Uuid.h"
#include "Util/Callback.h"
#include "Log/Log.h"
#include "Plugin/PluginKind.h"
#include "Protocol/PluginDescriptorValidation.h"
#include "Protocol/ProtocolValidation.h"
#include "PluginRegistrationValidator.h"
#include "plugins/PluginConstants.h"

namespace dcp {

namespace {

void WriteStatus(dcp::v1::OperationCode code, const std::string& message, dcp::v1::OperationStatus* status)
{
    status->set_code(code);
    status->set_message(message);
}

bool MatchesIpv4Cidr(const std::string& host, const std::string& rule)
{
    const std::size_t separator = rule.find('/');
    if (separator == std::string::npos) {
        return false;
    }
    in_addr hostAddress{};
    in_addr networkAddress{};
    if (inet_pton(AF_INET, host.c_str(), &hostAddress) != 1 ||
        inet_pton(AF_INET, rule.substr(0, separator).c_str(), &networkAddress) != 1) {
        return false;
    }
    int prefixLength = -1;
    const std::string prefix = rule.substr(separator + 1);
    const auto parseResult = std::from_chars(prefix.data(), prefix.data() + prefix.size(), prefixLength);
    if (parseResult.ec != std::errc{} || parseResult.ptr != prefix.data() + prefix.size() || prefixLength < 0 ||
        prefixLength > 32) {
        return false;
    }
    const std::uint32_t mask = prefixLength == 0 ? 0U : 0xFFFFFFFFU << (32 - prefixLength);
    return (ntohl(hostAddress.s_addr) & mask) == (ntohl(networkAddress.s_addr) & mask);
}

}  // namespace

PluginRegistrationService::PluginRegistrationService(PluginRegistrationPort* registrationPort,
                                                     PluginClient& pluginClient, std::int64_t leaseTtlMs,
                                                     PluginHandshakeOptions handshakeOptions)
    : m_registrationPort(registrationPort),
      m_pluginClient(pluginClient),
      m_leaseTtlMs(leaseTtlMs > 0 ? leaseTtlMs : kDefaultPluginLeaseTtlMs),
      m_handshakeOptions(std::move(handshakeOptions))
{
    m_handshakeOptions.timeout = std::max(std::chrono::milliseconds(1), m_handshakeOptions.timeout);
}

void PluginRegistrationService::SetAllowedEndpointHosts(std::vector<std::string> allowedHosts)
{
    m_allowedEndpointHosts = std::move(allowedHosts);
}

void PluginRegistrationService::RegisterPlugin(google::protobuf::RpcController* controller,
                                               const dcp::worker::v1::RegisterPluginRequest* request,
                                               dcp::worker::v1::RegisterPluginResponse* response,
                                               google::protobuf::Closure* done)
{
    (void)controller;
    brpc::ClosureGuard doneGuard(done);
    if (request == nullptr || !IsValidRegistrationRequest(*request)) {
        WriteStatus(dcp::v1::OPERATION_CODE_INVALID_ARGUMENT, "Plugin 注册字段无效", response->mutable_status());
        return;
    }
    const int port = *ExtractValidPluginEndpointPort(request->rpc_endpoint());
    if (!IsEndpointAllowed(request->rpc_endpoint())) {
        WriteStatus(dcp::v1::OPERATION_CODE_INVALID_ARGUMENT, "Plugin 发布地址无效或不在允许范围内",
                    response->mutable_status());
        return;
    }
    if (!VerifyPlugin(*request)) {
        WriteStatus(dcp::v1::OPERATION_CODE_UNAVAILABLE, "Plugin Handshake 验证失败", response->mutable_status());
        return;
    }

    const auto& descriptor = request->plugin_descriptor();
    const std::vector<std::string> capabilities = ListPluginCapabilities(descriptor);
    PluginRegistrationClaim claim;
    claim.routeKey = request->route_key();
    claim.instanceId = request->instance_id();
    claim.advertisedEndpoint = request->rpc_endpoint();
    claim.pluginVersion = request->plugin_version();
    claim.pluginType =
        descriptor.type() == dcp::v1::PLUGIN_TYPE_MODEL ? std::string(kModelPluginType) : std::string(kHostPluginType);
    claim.metadataDigest = request->metadata_digest();
    claim.modelInfo = request->model_info_json();
    claim.protocolVersion = request->protocol_version();
    claim.port = port;
    claim.pluginId = descriptor.plugin_id();
    claim.functions = capabilities;
    claim.leaseTtl = std::chrono::milliseconds(m_leaseTtlMs);

    const PluginRegistrationResult registration = m_registrationPort->Register(claim);
    if (!registration.IsSuccess()) {
        const dcp::v1::OperationCode code = registration.status == PluginRegistrationStatus::kConflict
                                                ? dcp::v1::OPERATION_CODE_ALREADY_EXISTS
                                                : dcp::v1::OPERATION_CODE_INVALID_ARGUMENT;
        WriteStatus(code, registration.message, response->mutable_status());
        return;
    }

    InvokeCallbackNoThrow("PluginRegistration.Persist", m_onPersist, registration.route);
    WriteStatus(dcp::v1::OPERATION_CODE_OK, registration.message, response->mutable_status());
    response->set_lease_ttl_ms(m_leaseTtlMs);
    INFOLOG("Plugin 已注册: route_key=%s instance_id=%s endpoint=%s", request->route_key().c_str(),
            request->instance_id().c_str(), request->rpc_endpoint().c_str());
    if (registration.IsChanged()) {
        InvokeCallbackNoThrow("PluginRegistration.AlgorithmsChanged", m_onAlgorithmsChanged);
    }
}

void PluginRegistrationService::RenewLease(google::protobuf::RpcController* controller,
                                           const dcp::worker::v1::RenewLeaseRequest* request,
                                           dcp::worker::v1::RenewLeaseResponse* response,
                                           google::protobuf::Closure* done)
{
    (void)controller;
    brpc::ClosureGuard doneGuard(done);
    if (request == nullptr || !IsValidRouteAndInstance(request->route_key(), request->instance_id())) {
        WriteStatus(dcp::v1::OPERATION_CODE_INVALID_ARGUMENT, "续租缺少 route_key 或 instance_id",
                    response->mutable_status());
        return;
    }
    if (!m_registrationPort->Renew(request->route_key(), request->instance_id(),
                                   std::chrono::milliseconds(m_leaseTtlMs))) {
        WriteStatus(dcp::v1::OPERATION_CODE_NOT_FOUND, "租约不存在或已过期，需要重新注册", response->mutable_status());
        return;
    }
    WriteStatus(dcp::v1::OPERATION_CODE_OK, "续租成功", response->mutable_status());
    response->set_lease_ttl_ms(m_leaseTtlMs);
}

void PluginRegistrationService::UnregisterPlugin(google::protobuf::RpcController* controller,
                                                 const dcp::worker::v1::UnregisterPluginRequest* request,
                                                 dcp::worker::v1::UnregisterPluginResponse* response,
                                                 google::protobuf::Closure* done)
{
    (void)controller;
    brpc::ClosureGuard doneGuard(done);
    if (request == nullptr || !IsValidRouteAndInstance(request->route_key(), request->instance_id())) {
        WriteStatus(dcp::v1::OPERATION_CODE_INVALID_ARGUMENT, "注销缺少 route_key 或 instance_id",
                    response->mutable_status());
        return;
    }
    if (!m_registrationPort->Unregister(request->route_key(), request->instance_id())) {
        WriteStatus(dcp::v1::OPERATION_CODE_NOT_FOUND, "Plugin 实例不存在", response->mutable_status());
        return;
    }

    WriteStatus(dcp::v1::OPERATION_CODE_OK, "注销成功", response->mutable_status());
}

bool PluginRegistrationService::VerifyPlugin(const dcp::worker::v1::RegisterPluginRequest& request)
{
    PluginRoute route;
    route.routeKey = request.route_key();
    route.instanceId = request.instance_id();
    route.advertisedEndpoint = request.rpc_endpoint();
    route.pluginVersion = request.plugin_version();
    route.metadataDigest = request.metadata_digest();
    route.protocolVersion = request.protocol_version();
    dcp::plugin::v1::PluginHandshakeResponse handshakeResponse;
    const PluginRpcResult result = m_pluginClient.Handshake(route, m_handshakeOptions.timeout, &handshakeResponse);
    if (!result.succeeded || handshakeResponse.status().code() != dcp::v1::OPERATION_CODE_OK) {
        return false;
    }
    return handshakeResponse.protocol_version() == request.protocol_version() &&
           handshakeResponse.route_key() == request.route_key() &&
           handshakeResponse.instance_id() == request.instance_id() &&
           handshakeResponse.plugin_version() == request.plugin_version() &&
           handshakeResponse.metadata_digest() == request.metadata_digest();
}

bool PluginRegistrationService::IsEndpointAllowed(const std::string& endpoint) const
{
    const std::size_t separator = endpoint.rfind(':');
    if (separator == std::string::npos || separator == 0 || separator + 1 >= endpoint.size()) {
        return false;
    }
    std::string host = endpoint.substr(0, separator);
    if (host.front() == '[' && host.back() == ']') {
        host = host.substr(1, host.size() - 2);
    }
    if (host == "0.0.0.0" || host == "::") {
        return false;
    }
    if (host == "127.0.0.1" || host == "localhost" || host == "::1") {
        return true;
    }
    return std::any_of(m_allowedEndpointHosts.begin(), m_allowedEndpointHosts.end(), [&host](const std::string& rule) {
        if (rule.empty()) {
            return false;
        }
        if (rule.find('/') != std::string::npos) {
            return MatchesIpv4Cidr(host, rule);
        }
        if (rule.front() != '.') {
            return host == rule;
        }
        return host.size() > rule.size() && host.compare(host.size() - rule.size(), rule.size(), rule) == 0;
    });
}

}  // namespace dcp
