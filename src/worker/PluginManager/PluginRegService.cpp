/**
 * @file PluginRegService.cpp
 * @brief Worker 侧 Plugin 注册与租约服务实现
 */

#include "PluginRegService.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstdint>

#include <arpa/inet.h>
#include <brpc/channel.h>
#include <brpc/closure_guard.h>
#include <brpc/controller.h>

#include "Base/Uuid.h"
#include "Log/Log.h"
#include "PluginManager/PluginKind.h"
#include "Protocol/ProtocolValidation.h"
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

/**
 * @brief 校验 Plugin 注册请求的协议版本、身份与字段边界
 * @param request 注册请求
 * @return 满足注册边界时返回 true
 */
bool IsValidRegistrationRequest(const dcp::worker::v1::RegisterPluginRequest& request)
{
    if (!IsValidRouteKey(request.route_key()) || !IsValidUuid(request.instance_id()) ||
        request.rpc_endpoint().empty() || request.rpc_endpoint().size() > kMaxPluginEndpointBytes ||
        request.protocol_version() != kPluginProtocolVersion || request.plugin_version().empty() ||
        request.plugin_version().size() > kMaxPluginVersionBytes || request.metadata_digest().empty() ||
        request.metadata_digest().size() > kMaxPluginMetadataDigestBytes) {
        return false;
    }

    if (!request.has_compatibility_metadata()) {
        return true;
    }
    const auto& metadata = request.compatibility_metadata();
    if (metadata.plugin_type().size() > kMaxPluginTypeBytes ||
        metadata.model_info().size() > kMaxPluginModelInfoBytes ||
        static_cast<std::size_t>(metadata.algorithms_size()) > kMaxPluginAlgorithms) {
        return false;
    }
    const bool algorithmsValid =
        std::all_of(metadata.algorithms().begin(), metadata.algorithms().end(), [](const std::string& algorithm) {
            return !algorithm.empty() && algorithm.size() <= kMaxPluginAlgorithmBytes;
        });
    if (!algorithmsValid) {
        return false;
    }

    const std::optional<PluginKind> pluginKind = ParsePluginKind(metadata.plugin_type());
    if (!pluginKind.has_value()) {
        return false;
    }
    if (*pluginKind == PluginKind::kHost) {
        return metadata.plugin_id() == -1 && metadata.model_info().empty();
    }
    return metadata.plugin_id() > 0 && !metadata.model_info().empty() &&
           request.route_key() == "model/" + std::to_string(metadata.plugin_id());
}

/**
 * @brief 校验续租或注销使用的 Plugin 实例身份
 * @param routeKey Plugin 路由身份
 * @param instanceId Plugin 进程实例 UUID
 * @return 身份字段有效时返回 true
 */
bool IsValidLeaseIdentity(const std::string& routeKey, const std::string& instanceId)
{
    return IsValidRouteKey(routeKey) && IsValidUuid(instanceId);
}

}  // namespace

PluginRegService::PluginRegService(PluginRegistrationPort* registrationPort, std::int64_t leaseTtlMs,
                                   PluginHandshakeOptions handshakeOptions)
    : m_registrationPort(registrationPort),
      m_leaseTtlMs(leaseTtlMs > 0 ? leaseTtlMs : kDefaultPluginLeaseTtlMs),
      m_handshakeOptions(std::move(handshakeOptions))
{
    m_handshakeOptions.maxAttempts = std::max(1, m_handshakeOptions.maxAttempts);
    m_handshakeOptions.attemptTimeout = std::max(std::chrono::milliseconds(1), m_handshakeOptions.attemptTimeout);
    m_handshakeOptions.totalBudget = std::max(std::chrono::milliseconds(1), m_handshakeOptions.totalBudget);
    m_handshakeOptions.retryDelay = std::max(std::chrono::milliseconds(0), m_handshakeOptions.retryDelay);
}

void PluginRegService::SetAllowedEndpointHosts(std::vector<std::string> allowedHosts)
{
    m_allowedEndpointHosts = std::move(allowedHosts);
}

void PluginRegService::CancelPendingHandshakes()
{
    m_handshakeStopping.store(true, std::memory_order_release);
    m_handshakeWaitCondition.notify_all();
}

void PluginRegService::RegisterPlugin(google::protobuf::RpcController* controller,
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

    const bool hasCompatibilityMetadata = request->has_compatibility_metadata();
    std::vector<std::string> algorithms;
    if (hasCompatibilityMetadata) {
        algorithms.assign(request->compatibility_metadata().algorithms().begin(),
                          request->compatibility_metadata().algorithms().end());
    }
    PluginRegistrationClaim claim;
    claim.routeKey = request->route_key();
    claim.instanceId = request->instance_id();
    claim.advertisedEndpoint = request->rpc_endpoint();
    claim.pluginVersion = request->plugin_version();
    claim.pluginType = hasCompatibilityMetadata ? request->compatibility_metadata().plugin_type() : "";
    claim.metadataDigest = request->metadata_digest();
    claim.modelInfo = hasCompatibilityMetadata ? request->compatibility_metadata().model_info() : "";
    claim.protocolVersion = request->protocol_version();
    claim.port = port;
    claim.pluginId = hasCompatibilityMetadata ? request->compatibility_metadata().plugin_id() : -1;
    claim.functions = algorithms;
    claim.leaseTtl = std::chrono::milliseconds(m_leaseTtlMs);

    const PluginRegistrationResult registration = m_registrationPort->Register(claim);
    if (!registration.IsSuccess()) {
        const dcp::v1::OperationCode code = registration.status == PluginRegistrationStatus::kConflict
                                                ? dcp::v1::OPERATION_CODE_ALREADY_EXISTS
                                                : dcp::v1::OPERATION_CODE_INVALID_ARGUMENT;
        WriteStatus(code, registration.message, response->mutable_status());
        return;
    }

    if (m_onPersist && hasCompatibilityMetadata) {
        m_onPersist(request->route_key(), port, request->plugin_version(), registration.route.pluginId,
                    registration.route.modelInfo, algorithms, registration.route.pluginType);
    }
    WriteStatus(dcp::v1::OPERATION_CODE_OK, registration.message, response->mutable_status());
    response->set_lease_ttl_ms(m_leaseTtlMs);
    INFOLOG("Plugin 已注册: route_key=%s instance_id=%s endpoint=%s", request->route_key().c_str(),
            request->instance_id().c_str(), request->rpc_endpoint().c_str());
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
    if (request == nullptr || !IsValidLeaseIdentity(request->route_key(), request->instance_id())) {
        WriteStatus(dcp::v1::OPERATION_CODE_INVALID_ARGUMENT, "续租身份不完整", response->mutable_status());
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

void PluginRegService::UnregisterPlugin(google::protobuf::RpcController* controller,
                                        const dcp::worker::v1::UnregisterPluginRequest* request,
                                        dcp::worker::v1::UnregisterPluginResponse* response,
                                        google::protobuf::Closure* done)
{
    (void)controller;
    brpc::ClosureGuard doneGuard(done);
    if (request == nullptr || !IsValidLeaseIdentity(request->route_key(), request->instance_id())) {
        WriteStatus(dcp::v1::OPERATION_CODE_INVALID_ARGUMENT, "注销身份不完整", response->mutable_status());
        return;
    }
    if (!m_registrationPort->Unregister(request->route_key(), request->instance_id())) {
        WriteStatus(dcp::v1::OPERATION_CODE_NOT_FOUND, "Plugin 实例不存在", response->mutable_status());
        return;
    }

    WriteStatus(dcp::v1::OPERATION_CODE_OK, "注销成功", response->mutable_status());
}

bool PluginRegService::VerifyPlugin(const dcp::worker::v1::RegisterPluginRequest& request)
{
    brpc::Channel channel;
    brpc::ChannelOptions options;
    options.protocol = kBrpcProtocol;
    options.connect_timeout_ms = static_cast<int>(std::max<std::int64_t>(1, m_handshakeOptions.attemptTimeout.count()));
    options.timeout_ms = options.connect_timeout_ms;
    options.max_retry = 0;
    if (channel.Init(request.rpc_endpoint().c_str(), &options) != 0) {
        return false;
    }

    dcp::plugin::v1::PluginRuntimeService_Stub stub(&channel);
    dcp::plugin::v1::PluginHandshakeRequest handshakeRequest;
    handshakeRequest.set_protocol_version(request.protocol_version());
    handshakeRequest.set_expected_route_key(request.route_key());
    handshakeRequest.set_expected_instance_id(request.instance_id());
    handshakeRequest.set_expected_plugin_version(request.plugin_version());
    handshakeRequest.set_expected_metadata_digest(request.metadata_digest());
    const auto startedAt = std::chrono::steady_clock::now();
    const auto deadline = startedAt + m_handshakeOptions.totalBudget;
    for (int attempt = 0; attempt < m_handshakeOptions.maxAttempts; ++attempt) {
        if (m_handshakeStopping.load(std::memory_order_acquire)) {
            return false;
        }
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) {
            return false;
        }
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now);
        const auto attemptTimeout = std::min(m_handshakeOptions.attemptTimeout, remaining);
        dcp::plugin::v1::PluginHandshakeResponse handshakeResponse;
        brpc::Controller controller;
        controller.set_timeout_ms(static_cast<int>(std::max<std::int64_t>(1, attemptTimeout.count())));
        stub.Handshake(&controller, &handshakeRequest, &handshakeResponse, nullptr);
        if (controller.Failed() || handshakeResponse.status().code() != dcp::v1::OPERATION_CODE_OK) {
            std::unique_lock<std::mutex> lock(m_handshakeWaitMutex);
            const auto retryDeadline =
                std::min(deadline, std::chrono::steady_clock::now() + m_handshakeOptions.retryDelay);
            m_handshakeWaitCondition.wait_until(
                lock, retryDeadline, [this]() { return m_handshakeStopping.load(std::memory_order_acquire); });
            continue;
        }
        return handshakeResponse.protocol_version() == request.protocol_version() &&
               handshakeResponse.route_key() == request.route_key() &&
               handshakeResponse.instance_id() == request.instance_id() &&
               handshakeResponse.plugin_version() == request.plugin_version() &&
               handshakeResponse.metadata_digest() == request.metadata_digest();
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
