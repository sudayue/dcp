/**
 * @file PluginRegService.cpp
 * @brief Worker 侧插件注册服务实现
 *
 * catalog id 匹配已下沉到 PluginHost 侧，本服务直接使用 request->id()。
 */

#include "PluginRegService.h"

#include <chrono>

#include <brpc/channel.h>
#include <brpc/controller.h>
#include <brpc/closure_guard.h>

#include "PluginRegistry.h"
#include "Config/AppConfig.h"
#include "plugins/PluginConstants.h"
#include "plugin_runtime.pb.h"
#include "Log/Log.h"

namespace dcp {

namespace {

/// 单次 Handshake RPC：构造请求、校验 code==0 且 protocol_version 匹配。
/// VerifyPlugin 在重试循环中调用本函数（插件进程可能刚启动，需稍候）。
bool DoHandshakeRpc(dcp::plugin::v1::PluginRuntimeService_Stub& stub, int expectedProtocolVersion, int timeoutMs)
{
    dcp::plugin::v1::PluginHandshakeRequest req;
    req.set_protocol_version(expectedProtocolVersion);

    dcp::plugin::v1::PluginHandshakeResponse resp;
    brpc::Controller cntl;
    cntl.set_timeout_ms(timeoutMs);

    stub.Handshake(&cntl, &req, &resp, nullptr);

    if (cntl.Failed()) {
        return false;
    }
    if (resp.code() != 0) {
        return false;
    }
    if (resp.protocol_version() != expectedProtocolVersion) {
        return false;
    }
    return true;
}

}  // namespace

PluginRegService::PluginRegService(PluginRegistry* registry) : m_registry(registry) {}

void PluginRegService::RegisterModel(google::protobuf::RpcController* /*cntl*/,
                                     const dcp::worker::v1::RegisterModelRequest* request,
                                     dcp::worker::v1::RegisterModelResponse* response, google::protobuf::Closure* done)
{
    brpc::ClosureGuard doneGuard(done);

    if (!request) {
        response->set_code(kPluginErrorRegistrationFailure);
        response->set_message("注册请求为空");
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

    // 反连插件做 Handshake 验证
    if (!VerifyPlugin(advertisedEndpoint, *request)) {
        response->set_code(kPluginErrorRegistrationFailure);
        response->set_message("插件 Handshake 验证失败");
        return;
    }

    // 提取 functions 列表
    std::vector<std::string> functions;
    functions.reserve(request->functions_size());
    for (const auto& func : request->functions()) {
        functions.push_back(func);
    }

    // catalog id 由 PluginHost 侧匹配后通过 request->id() 上报，直接使用
    int catalogId = request->id();

    PluginRegistrationClaim claim;
    claim.pluginId = pluginId;
    claim.instanceId = instanceId;
    claim.advertisedEndpoint = advertisedEndpoint;
    claim.pluginVersion = request->model_version();
    claim.pluginType = request->type();
    claim.metadataDigest = request->metadata_digest();
    claim.modelInfo = request->model_info();
    claim.port = port;
    claim.catalogId = catalogId;
    claim.functions = functions;
    claim.legacy = isLegacyRequest;
    claim.leaseTtl = std::chrono::milliseconds(kDefaultPluginLeaseTtlMs);

    const PluginRegistrationResult registration = m_registry->Register(claim);
    if (!registration.IsSuccess()) {
        response->set_code(kPluginErrorRegistrationFailure);
        response->set_message(registration.message);
        return;
    }

    // 持久化到 SQLite
    if (m_onPersist) {
        m_onPersist(pluginId, port, request->model_version(), catalogId, request->model_info(), functions,
                    request->type());
    }

    response->set_code(0);
    response->set_message("注册成功");
    response->set_generation(registration.route.generation);
    response->set_lease_token(registration.route.leaseToken);
    response->set_lease_ttl_ms(kDefaultPluginLeaseTtlMs);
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
        if (m_onRemove) {
            m_onRemove(request->plugin_id());
        }
        response->set_code(0);
        response->set_message("注销成功");

        if (m_onAlgorithmsChanged) {
            m_onAlgorithmsChanged();
        }
    } else {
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

    const auto route = m_registry->FindRoute(request->plugin_id());
    if (!route.has_value()) {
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
        response->set_code(kPluginErrorRegistrationFailure);
        response->set_message("租约身份已过期，需要重新注册");
        return;
    }

    response->set_code(0);
    response->set_message("续租成功");
    response->set_lease_ttl_ms(kDefaultPluginLeaseTtlMs);
}

bool PluginRegService::VerifyPlugin(const std::string& endpoint,
                                    const dcp::worker::v1::RegisterModelRequest& /*request*/)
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
        if (DoHandshakeRpc(stub, 2, 2000)) {
            return true;  // Handshake 成功
        }
    }

    ERRLOG("handshake failed for %s after retries", endpoint.c_str());
    return false;
}

}  // namespace dcp
