/**
 * @file PluginRegService.cpp
 * @brief Worker 侧插件注册服务实现
 *
 * Model ID 由 ModelManager 侧匹配，本服务直接传递 request->id() 并由注册表校验类型约束。
 */

#include "PluginRegService.h"

#include <algorithm>
#include <chrono>
#include <charconv>
#include <set>

#include <arpa/inet.h>
#include <brpc/channel.h>
#include <brpc/controller.h>
#include <brpc/closure_guard.h>

#include "PluginRegistry.h"
#include "Log/Log.h"
#include "Observability/PluginMetrics.h"
#include "Runtime/RuntimeDefaults.h"
#include "Security/PluginRequestAuth.h"
#include "plugins/PluginConstants.h"
#include "plugin_runtime.pb.h"

namespace dcp {

namespace {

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

/// 单次 Handshake RPC：构造请求、校验 code==0 且 protocol_version 匹配。
/// VerifyPlugin 在重试循环中调用本函数（插件进程可能刚启动，需稍候）。
bool DoHandshakeRpc(dcp::plugin::v1::PluginRuntimeService_Stub& stub, int expectedProtocolVersion, int timeoutMs,
                    const dcp::worker::v1::RegisterModelRequest& registration,
                    dcp::plugin::v1::PluginHandshakeResponse* response)
{
    dcp::plugin::v1::PluginHandshakeRequest req;
    req.set_protocol_version(expectedProtocolVersion);
    req.set_expected_plugin_id(registration.plugin_id());
    req.set_expected_instance_id(registration.instance_id());
    req.set_expected_plugin_version(registration.model_version());
    req.set_expected_metadata_digest(registration.metadata_digest());
    for (const auto& algorithm : registration.functions()) {
        req.add_expected_algorithms(algorithm);
    }

    brpc::Controller cntl;
    cntl.set_timeout_ms(timeoutMs);

    stub.Handshake(&cntl, &req, response, nullptr);

    if (cntl.Failed()) {
        return false;
    }
    if (response->code() != 0) {
        return false;
    }
    if (response->protocol_version() != expectedProtocolVersion) {
        return false;
    }
    return true;
}

}  // namespace

PluginRegService::PluginRegService(PluginRegistry* registry) : m_registry(registry) {}

void PluginRegService::SetAllowedEndpointHosts(std::vector<std::string> allowedHosts)
{
    m_allowedEndpointHosts = std::move(allowedHosts);
}

void PluginRegService::SetRegistrationSecret(std::string secret)
{
    std::lock_guard<std::mutex> lock(m_authMutex);
    m_registrationSecret = std::move(secret);
    m_seenNonces.clear();
}

void PluginRegService::RegisterModel(google::protobuf::RpcController* /*cntl*/,
                                     const dcp::worker::v1::RegisterModelRequest* request,
                                     dcp::worker::v1::RegisterModelResponse* response, google::protobuf::Closure* done)
{
    brpc::ClosureGuard doneGuard(done);
    const auto registrationStartedAt = std::chrono::steady_clock::now();

    if (!request) {
        response->set_code(kPluginErrorRegistrationFailure);
        response->set_message("注册请求为空");
        return;
    }
    if (!AcceptAuthenticatedNonce(request->auth_timestamp_ms(), request->auth_nonce(),
                                  VerifyPluginRequest(m_registrationSecret, *request))) {
        PluginMetrics::Instance().RecordAuthenticationRejected();
        PluginMetrics::Instance().RecordRegistrationRejected();
        response->set_code(kPluginErrorRegistrationFailure);
        response->set_message("插件注册鉴权失败");
        return;
    }

    const std::string& pluginId = request->plugin_id();
    if (pluginId.empty()) {
        response->set_code(kPluginErrorRegistrationFailure);
        response->set_message("缺少 plugin_id");
        return;
    }

    int port = request->port();
    if (port <= 0 || port > 65535) {
        WARNLOG("invalid port %d from plugin_id=%s", port, pluginId.c_str());
        response->set_code(kPluginErrorRegistrationFailure);
        response->set_message("插件端口无效");
        return;
    }

    const bool isLegacyRequest = request->instance_id().empty();
    const std::string advertisedEndpoint =
        request->advertised_endpoint().empty() ? "127.0.0.1:" + std::to_string(port) : request->advertised_endpoint();
    const std::string instanceId =
        isLegacyRequest ? "legacy:" + pluginId + ":" + std::to_string(port) : request->instance_id();

    if (!IsEndpointAllowed(advertisedEndpoint)) {
        PluginMetrics::Instance().RecordEndpointRejected();
        PluginMetrics::Instance().RecordRegistrationRejected();
        WARNLOG("拒绝不在允许范围内的插件反连地址: plugin_id=%s endpoint=%s", pluginId.c_str(),
                advertisedEndpoint.c_str());
        response->set_code(kPluginErrorRegistrationFailure);
        response->set_message("插件发布地址不在允许范围内");
        return;
    }

    // 反连插件做 Handshake 验证
    const auto handshakeStartedAt = std::chrono::steady_clock::now();
    if (!VerifyPlugin(advertisedEndpoint, *request)) {
        const auto handshakeLatency = std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now() - handshakeStartedAt);
        PluginMetrics::Instance().RecordHandshakeRejected(handshakeLatency.count());
        PluginMetrics::Instance().RecordRegistrationRejected();
        response->set_code(kPluginErrorRegistrationFailure);
        response->set_message("插件 Handshake 验证失败");
        return;
    }
    const auto handshakeLatency =
        std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - handshakeStartedAt);
    PluginMetrics::Instance().RecordHandshakeSuccess(handshakeLatency.count());

    // 提取 functions 列表
    std::vector<std::string> functions;
    functions.reserve(request->functions_size());
    for (const auto& func : request->functions()) {
        functions.push_back(func);
    }

    // ModelManager 已从 PROPOGATION.json 匹配 Model ID；PluginHost 应上报 -1。
    const int modelId = request->id();

    PluginRegistrationClaim claim;
    claim.pluginId = pluginId;
    claim.instanceId = instanceId;
    claim.advertisedEndpoint = advertisedEndpoint;
    claim.pluginVersion = request->model_version();
    claim.pluginType = request->type();
    claim.metadataDigest = request->metadata_digest();
    claim.modelInfo = request->model_info();
    claim.port = port;
    claim.modelId = modelId;
    claim.functions = functions;
    claim.legacy = isLegacyRequest;
    claim.leaseTtl = std::chrono::milliseconds(kDefaultPluginLeaseTtlMs);

    const PluginRegistrationResult registration = m_registry->Register(claim);
    if (!registration.IsSuccess()) {
        PluginMetrics::Instance().RecordRegistrationRejected();
        response->set_code(kPluginErrorRegistrationFailure);
        response->set_message(registration.message);
        return;
    }

    if (isLegacyRequest && request->type().empty()) {
        WARNLOG("旧版插件注册未声明类型，已按字段推断: plugin_id=%s inferred_type=%s", pluginId.c_str(),
                registration.route.pluginType.c_str());
    }

    // 持久化到 SQLite
    if (m_onPersist) {
        m_onPersist(pluginId, port, request->model_version(), registration.route.modelId, request->model_info(),
                    functions, registration.route.pluginType);
    }

    response->set_code(0);
    response->set_message("注册成功");
    response->set_generation(registration.route.generation);
    response->set_lease_token(registration.route.leaseToken);
    response->set_lease_ttl_ms(kDefaultPluginLeaseTtlMs);
    const auto registrationLatency =
        std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - registrationStartedAt);
    PluginMetrics::Instance().RecordRegistrationSuccess(registrationLatency.count());
    PluginMetrics::Instance().SetLivePluginInstances(static_cast<std::int64_t>(m_registry->Count()));
    INFOLOG("插件已注册: plugin_id=%s instance_id=%s generation=%llu endpoint=%s", pluginId.c_str(), instanceId.c_str(),
            static_cast<unsigned long long>(registration.route.generation), advertisedEndpoint.c_str());

    // 通知 WorkerApp 聚合算法列表上报 Master
    if (m_onAlgorithmsChanged) {
        m_onAlgorithmsChanged();
    }
}

void PluginRegService::UnregisterModel(google::protobuf::RpcController* /*cntl*/,
                                       const dcp::worker::v1::UnregisterModelRequest* request,
                                       dcp::worker::v1::UnregisterModelResponse* response,
                                       google::protobuf::Closure* done)
{
    brpc::ClosureGuard doneGuard(done);

    if (!request) {
        response->set_code(kPluginErrorRegistrationFailure);
        response->set_message("注销请求为空");
        return;
    }
    if (!AcceptAuthenticatedNonce(request->auth_timestamp_ms(), request->auth_nonce(),
                                  VerifyPluginRequest(m_registrationSecret, *request))) {
        PluginMetrics::Instance().RecordAuthenticationRejected();
        response->set_code(kPluginErrorRegistrationFailure);
        response->set_message("插件注销鉴权失败");
        return;
    }

    bool removed = false;
    if (request->instance_id().empty() && request->generation() == 0 && request->lease_token().empty()) {
        removed = m_registry->UnregisterLegacy(request->plugin_id());
    } else {
        const auto route = m_registry->FindRoute(request->plugin_id());
        if (route.has_value()) {
            PluginRouteIdentity identity;
            identity.pluginId = request->plugin_id();
            identity.instanceId = request->instance_id();
            identity.advertisedEndpoint = route->advertisedEndpoint;
            identity.generation = request->generation();
            identity.leaseToken = request->lease_token();
            removed = m_registry->Unregister(identity);
        }
    }

    if (removed) {
        PluginMetrics::Instance().SetLivePluginInstances(static_cast<std::int64_t>(m_registry->Count()));
        if (m_onRemove) {
            m_onRemove(request->plugin_id());
        }
        response->set_code(0);
        response->set_message("注销成功");

        if (m_onAlgorithmsChanged) {
            m_onAlgorithmsChanged();
        }
    } else {
        PluginMetrics::Instance().RecordStaleOperation();
        response->set_code(kPluginErrorRegistrationFailure);
        response->set_message("实例身份已过期或插件不存在");
    }
}

void PluginRegService::RenewModel(google::protobuf::RpcController* /*cntl*/,
                                  const dcp::worker::v1::RenewModelRequest* request,
                                  dcp::worker::v1::RenewModelResponse* response, google::protobuf::Closure* done)
{
    brpc::ClosureGuard doneGuard(done);
    if (request == nullptr) {
        response->set_code(kPluginErrorRegistrationFailure);
        response->set_message("续租请求为空");
        return;
    }
    if (!AcceptAuthenticatedNonce(request->auth_timestamp_ms(), request->auth_nonce(),
                                  VerifyPluginRequest(m_registrationSecret, *request))) {
        PluginMetrics::Instance().RecordAuthenticationRejected();
        PluginMetrics::Instance().RecordRenewRejected();
        response->set_code(kPluginErrorRegistrationFailure);
        response->set_message("插件续租鉴权失败");
        return;
    }

    const auto route = m_registry->FindRoute(request->plugin_id());
    if (!route.has_value()) {
        PluginMetrics::Instance().RecordRenewRejected();
        response->set_code(kPluginErrorRegistrationFailure);
        response->set_message("插件实例不存在，需要重新注册");
        return;
    }

    PluginRouteIdentity identity;
    identity.pluginId = request->plugin_id();
    identity.instanceId = request->instance_id();
    identity.advertisedEndpoint = route->advertisedEndpoint;
    identity.generation = request->generation();
    identity.leaseToken = request->lease_token();
    if (!m_registry->Renew(identity, std::chrono::milliseconds(kDefaultPluginLeaseTtlMs))) {
        PluginMetrics::Instance().RecordRenewRejected();
        PluginMetrics::Instance().RecordStaleOperation();
        response->set_code(kPluginErrorRegistrationFailure);
        response->set_message("租约身份已过期，需要重新注册");
        return;
    }

    response->set_code(0);
    response->set_message("续租成功");
    response->set_lease_ttl_ms(kDefaultPluginLeaseTtlMs);
    PluginMetrics::Instance().RecordRenewSuccess();
}

bool PluginRegService::VerifyPlugin(const std::string& endpoint, const dcp::worker::v1::RegisterModelRequest& request)
{
    brpc::Channel channel;
    brpc::ChannelOptions options;
    options.protocol = kBrpcProtocol;
    options.connect_timeout_ms = kPluginConnectTimeoutMs;
    options.timeout_ms = kPluginConnectTimeoutMs;
    options.max_retry = 0;

    if (channel.Init(endpoint.c_str(), &options) != 0) {
        ERRLOG("failed to init channel to %s for handshake", endpoint.c_str());
        return false;
    }

    dcp::plugin::v1::PluginRuntimeService_Stub stub(&channel);

    // 轮询 Handshake（插件可能刚启动，稍等片刻）
    for (int attempt = 0; attempt < 10; ++attempt) {
        dcp::plugin::v1::PluginHandshakeResponse response;
        if (!DoHandshakeRpc(stub, kPluginProtocolVersion, 2000, request, &response)) {
            continue;
        }
        const std::set<std::string> registeredAlgorithms(request.functions().begin(), request.functions().end());
        const std::set<std::string> runtimeAlgorithms(response.algorithms().begin(), response.algorithms().end());
        if (response.plugin_id() == request.plugin_id() && response.instance_id() == request.instance_id() &&
            response.plugin_version() == request.model_version() && runtimeAlgorithms == registeredAlgorithms &&
            response.metadata_digest() == request.metadata_digest()) {
            return true;
        }
        WARNLOG("插件 Handshake 身份不一致: endpoint=%s plugin_id=%s", endpoint.c_str(), request.plugin_id().c_str());
        return false;
    }

    ERRLOG("handshake failed for %s after retries", endpoint.c_str());
    return false;
}

bool PluginRegService::IsEndpointAllowed(const std::string& endpoint) const
{
    const std::size_t separator = endpoint.rfind(':');
    if (separator == std::string::npos || separator == 0 || separator + 1 >= endpoint.size()) {
        return false;
    }
    std::string host = endpoint.substr(0, separator);
    int port = 0;
    const std::string portText = endpoint.substr(separator + 1);
    const auto portResult = std::from_chars(portText.data(), portText.data() + portText.size(), port);
    if (portResult.ec != std::errc{} || portResult.ptr != portText.data() + portText.size() || port <= 0 ||
        port > 65535) {
        return false;
    }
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

bool PluginRegService::AcceptAuthenticatedNonce(std::int64_t timestampMs, const std::string& nonce, bool signatureValid)
{
    if (m_registrationSecret.empty()) {
        return true;
    }
    constexpr std::int64_t kAllowedClockSkewMs = 5 * 60 * 1000;
    const std::int64_t nowMs = CurrentUnixTimeMs();
    if (!signatureValid || nonce.empty() || timestampMs < nowMs - kAllowedClockSkewMs ||
        timestampMs > nowMs + kAllowedClockSkewMs) {
        return false;
    }
    std::lock_guard<std::mutex> lock(m_authMutex);
    for (auto iterator = m_seenNonces.begin(); iterator != m_seenNonces.end();) {
        if (iterator->second < nowMs - kAllowedClockSkewMs) {
            iterator = m_seenNonces.erase(iterator);
        } else {
            ++iterator;
        }
    }
    return m_seenNonces.emplace(nonce, timestampMs).second;
}

}  // namespace dcp
