/**
 * @file PluginRegService.cpp
 * @brief Worker 侧 Plugin 注册与租约服务实现
 */

#include "PluginRegService.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <set>

#include <arpa/inet.h>
#include <brpc/channel.h>
#include <brpc/closure_guard.h>
#include <brpc/controller.h>

#include "PluginRegistry.h"
#include "Log/Log.h"
#include "Protocol/ProtocolValidation.h"
#include "Base/Uuid.h"
#include "plugin_runtime.pb.h"
#include "plugins/PluginConstants.h"

namespace dcp {

namespace {

constexpr char kBrpcProtocol[] = "baidu_std";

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

PluginRegService::PluginRegService(PluginRegistry* registry) : m_registry(registry) {}

void PluginRegService::SetAllowedEndpointHosts(std::vector<std::string> allowedHosts)
{
    m_allowedEndpointHosts = std::move(allowedHosts);
}

void PluginRegService::RegisterPlugin(google::protobuf::RpcController* controller,
                                      const dcp::worker::v1::RegisterPluginRequest* request,
                                      dcp::worker::v1::RegisterPluginResponse* response,
                                      google::protobuf::Closure* done)
{
    (void)controller;
    brpc::ClosureGuard doneGuard(done);
    if (request == nullptr || !IsValidRouteKey(request->route_key()) || request->plugin_id().empty() ||
        !IsValidUuid(request->instance_id()) || request->rpc_endpoint().empty() || request->protocol_version() == 0 ||
        request->plugin_version().empty() || request->metadata_digest().empty()) {
        WriteStatus(dcp::v1::OPERATION_CODE_INVALID_ARGUMENT, "Plugin 注册字段无效", response->mutable_status());
        return;
    }
    const int port = ExtractPort(request->rpc_endpoint());
    if (port <= 0 || !IsEndpointAllowed(request->rpc_endpoint())) {
        WriteStatus(dcp::v1::OPERATION_CODE_INVALID_ARGUMENT, "Plugin 发布地址无效或不在允许范围内",
                    response->mutable_status());
        return;
    }
    if (!VerifyPlugin(*request)) {
        WriteStatus(dcp::v1::OPERATION_CODE_UNAVAILABLE, "Plugin Handshake 验证失败", response->mutable_status());
        return;
    }

    std::vector<std::string> algorithms(request->compatibility_metadata().algorithms().begin(),
                                        request->compatibility_metadata().algorithms().end());
    PluginRegistrationClaim claim;
    claim.routeKey = request->route_key();
    claim.pluginId = request->plugin_id();
    claim.instanceId = request->instance_id();
    claim.advertisedEndpoint = request->rpc_endpoint();
    claim.pluginVersion = request->plugin_version();
    claim.pluginType = request->compatibility_metadata().plugin_type();
    claim.metadataDigest = request->metadata_digest();
    claim.modelInfo = request->compatibility_metadata().model_info();
    claim.protocolVersion = request->protocol_version();
    claim.port = port;
    claim.modelId = request->compatibility_metadata().catalog_id();
    claim.functions = algorithms;
    claim.leaseTtl = std::chrono::milliseconds(kDefaultPluginLeaseTtlMs);

    const PluginRegistrationResult registration = m_registry->Register(claim);
    if (!registration.IsSuccess()) {
        const dcp::v1::OperationCode code = registration.status == PluginRegistrationStatus::kConflict
                                                ? dcp::v1::OPERATION_CODE_ALREADY_EXISTS
                                                : dcp::v1::OPERATION_CODE_INVALID_ARGUMENT;
        WriteStatus(code, registration.message, response->mutable_status());
        return;
    }

    if (m_onPersist) {
        m_onPersist(request->plugin_id(), port, request->plugin_version(), registration.route.modelId,
                    registration.route.modelInfo, algorithms, registration.route.pluginType);
    }
    WriteStatus(dcp::v1::OPERATION_CODE_OK, registration.message, response->mutable_status());
    response->set_lease_ttl_ms(kDefaultPluginLeaseTtlMs);
    INFOLOG("Plugin 已注册: route_key=%s plugin_id=%s instance_id=%s endpoint=%s", request->route_key().c_str(),
            request->plugin_id().c_str(), request->instance_id().c_str(), request->rpc_endpoint().c_str());
    if (registration.IsChanged() && m_onAlgorithmsChanged) {
        m_onAlgorithmsChanged();
    }
}

void PluginRegService::RenewLease(google::protobuf::RpcController* controller,
                                  const dcp::worker::v1::RenewLeaseRequest* request,
                                  dcp::worker::v1::RenewLeaseResponse* response, google::protobuf::Closure* done)
{
    (void)controller;
    brpc::ClosureGuard doneGuard(done);
    if (request == nullptr || request->plugin_id().empty() || request->instance_id().empty()) {
        WriteStatus(dcp::v1::OPERATION_CODE_INVALID_ARGUMENT, "续租身份不完整", response->mutable_status());
        return;
    }
    if (!m_registry->Renew(request->plugin_id(), request->instance_id(),
                           std::chrono::milliseconds(kDefaultPluginLeaseTtlMs))) {
        WriteStatus(dcp::v1::OPERATION_CODE_NOT_FOUND, "租约不存在或已过期，需要重新注册", response->mutable_status());
        return;
    }
    WriteStatus(dcp::v1::OPERATION_CODE_OK, "续租成功", response->mutable_status());
    response->set_lease_ttl_ms(kDefaultPluginLeaseTtlMs);
}

void PluginRegService::UnregisterPlugin(google::protobuf::RpcController* controller,
                                        const dcp::worker::v1::UnregisterPluginRequest* request,
                                        dcp::worker::v1::UnregisterPluginResponse* response,
                                        google::protobuf::Closure* done)
{
    (void)controller;
    brpc::ClosureGuard doneGuard(done);
    if (request == nullptr || request->plugin_id().empty() || request->instance_id().empty()) {
        WriteStatus(dcp::v1::OPERATION_CODE_INVALID_ARGUMENT, "注销身份不完整", response->mutable_status());
        return;
    }
    if (!m_registry->Unregister(request->plugin_id(), request->instance_id())) {
        WriteStatus(dcp::v1::OPERATION_CODE_NOT_FOUND, "Plugin 实例不存在", response->mutable_status());
        return;
    }

    if (m_onRemove && !m_registry->FindRoute(request->plugin_id()).has_value()) {
        m_onRemove(request->plugin_id());
    }
    WriteStatus(dcp::v1::OPERATION_CODE_OK, "注销成功", response->mutable_status());
    if (m_onAlgorithmsChanged) {
        m_onAlgorithmsChanged();
    }
}

bool PluginRegService::VerifyPlugin(const dcp::worker::v1::RegisterPluginRequest& request)
{
    brpc::Channel channel;
    brpc::ChannelOptions options;
    options.protocol = kBrpcProtocol;
    options.connect_timeout_ms = kPluginConnectTimeoutMs;
    options.timeout_ms = kPluginConnectTimeoutMs;
    options.max_retry = 0;
    if (channel.Init(request.rpc_endpoint().c_str(), &options) != 0) {
        return false;
    }

    dcp::plugin::v1::PluginRuntimeService_Stub stub(&channel);
    dcp::plugin::v1::PluginHandshakeRequest handshakeRequest;
    handshakeRequest.set_protocol_version(static_cast<int>(request.protocol_version()));
    handshakeRequest.set_expected_plugin_id(request.plugin_id());
    handshakeRequest.set_expected_instance_id(request.instance_id());
    handshakeRequest.set_expected_plugin_version(request.plugin_version());
    handshakeRequest.set_expected_metadata_digest(request.metadata_digest());
    for (const auto& algorithm : request.compatibility_metadata().algorithms()) {
        handshakeRequest.add_expected_algorithms(algorithm);
    }

    for (int attempt = 0; attempt < 10; ++attempt) {
        dcp::plugin::v1::PluginHandshakeResponse handshakeResponse;
        brpc::Controller controller;
        controller.set_timeout_ms(2000);
        stub.Handshake(&controller, &handshakeRequest, &handshakeResponse, nullptr);
        if (controller.Failed() || handshakeResponse.code() != 0) {
            continue;
        }
        const std::set<std::string> registeredAlgorithms(request.compatibility_metadata().algorithms().begin(),
                                                         request.compatibility_metadata().algorithms().end());
        const std::set<std::string> runtimeAlgorithms(handshakeResponse.algorithms().begin(),
                                                      handshakeResponse.algorithms().end());
        return handshakeResponse.protocol_version() == static_cast<int>(request.protocol_version()) &&
               handshakeResponse.plugin_id() == request.plugin_id() &&
               handshakeResponse.instance_id() == request.instance_id() &&
               handshakeResponse.plugin_version() == request.plugin_version() &&
               handshakeResponse.metadata_digest() == request.metadata_digest() &&
               runtimeAlgorithms == registeredAlgorithms;
    }
    return false;
}

bool PluginRegService::IsEndpointAllowed(const std::string& endpoint) const
{
    const std::size_t separator = endpoint.rfind(':');
    if (separator == std::string::npos || separator == 0 || separator + 1 >= endpoint.size()) {
        return false;
    }
    std::string host = endpoint.substr(0, separator);
    if (host.front() == '[' && host.back() == ']') {
        host = host.substr(1, host.size() - 2);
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

int PluginRegService::ExtractPort(const std::string& endpoint)
{
    const std::size_t separator = endpoint.rfind(':');
    if (separator == std::string::npos || separator + 1 >= endpoint.size()) {
        return -1;
    }
    int port = -1;
    const std::string portText = endpoint.substr(separator + 1);
    const auto parseResult = std::from_chars(portText.data(), portText.data() + portText.size(), port);
    if (parseResult.ec != std::errc{} || parseResult.ptr != portText.data() + portText.size() || port <= 0 ||
        port > 65535) {
        return -1;
    }
    return port;
}

}  // namespace dcp
