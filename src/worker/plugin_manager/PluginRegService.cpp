/**
 * @file PluginRegService.cpp
 * @brief Worker 侧插件注册服务实现
 *
 * catalog id 匹配已下沉到 PluginHost 侧，本服务直接使用 request->id()。
 */

#include "PluginRegService.h"

#include <brpc/channel.h>
#include <brpc/controller.h>
#include <brpc/closure_guard.h>

#include "PluginRegistry.h"
#include "PluginMetaStore.h"
#include "plugin/PluginConstants.h"
#include "plugin_runtime.pb.h"
#include "utils/log.h"

namespace dcp {

namespace {

/// 单次 Handshake RPC：构造请求、校验 code==0 且 protocol_version 匹配。
/// VerifyPlugin 在重试循环中调用本函数（插件进程可能刚启动，需稍候）。
bool DoHandshakeRpc(dcp::plugin::v1::PluginRuntimeService_Stub& stub,
                    int expectedProtocolVersion,
                    int timeoutMs)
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

PluginRegService::PluginRegService(PluginRegistry* registry, PluginMetaStore* metaStore)
    : m_registry(registry), m_metaStore(metaStore) {}

void PluginRegService::RegisterModel(google::protobuf::RpcController* /*cntl*/,
                                     const dcp::worker::v1::RegisterModelRequest* request,
                                     dcp::worker::v1::RegisterModelResponse* response,
                                     google::protobuf::Closure* done)
{
    brpc::ClosureGuard doneGuard(done);

    if (!request) {
        response->set_code(kPluginErrorRegistrationFailure);
        response->set_message("null request");
        return;
    }

    const std::string& pluginId = request->plugin_id();
    if (pluginId.empty()) {
        response->set_code(kPluginErrorRegistrationFailure);
        response->set_message("plugin_id is required");
        return;
    }

    int port = request->port();
    if (port <= 0 || port > 65535) {
        WARNLOG("PluginRegService: invalid port %d from plugin_id=%s", port, pluginId.c_str());
        response->set_code(kPluginErrorRegistrationFailure);
        response->set_message("invalid port");
        return;
    }

    // 反连插件做 Handshake 验证
    if (!VerifyPlugin(port, *request)) {
        response->set_code(kPluginErrorRegistrationFailure);
        response->set_message("handshake verification failed");
        return;
    }

    // 提取 functions 列表
    std::vector<std::string> functions;
    functions.reserve(request->functions_size());
    for (const auto& f : request->functions()) {
        functions.push_back(f);
    }

    // 注册到路由表（同 pluginId 幂等或崩溃恢复覆盖，均返回 true）
    if (!m_registry->Register(pluginId, port, functions)) {
        response->set_code(kPluginErrorRegistrationFailure);
        response->set_message("register model failed");
        return;
    }

    // catalog id 由 PluginHost 侧匹配后通过 request->id() 上报，直接使用
    int catalogId = request->id();

    // 注册元数据到 PluginMetaStore（如果有 model_info）
    if (m_metaStore && !request->model_info().empty()) {
        m_metaStore->Register(pluginId, catalogId, request->model_info());
    }

    response->set_code(0);
    response->set_message("ok");
    INFOLOG("PluginRegService: model registered — plugin_id=%s id=%d port=%d functions=%zu",
            pluginId.c_str(), catalogId, port, functions.size());

    // 通知 WorkerApp 聚合算法列表上报 Master（ListAlgorithms 数据来源）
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
        response->set_message("null request");
        return;
    }

    if (m_registry->Unregister(request->plugin_id())) {
        // 同步清理元数据
        if (m_metaStore) {
            m_metaStore->Unregister(request->plugin_id());
        }
        response->set_code(0);
        response->set_message("ok");

        // 通知 WorkerApp 聚合算法列表上报 Master
        if (m_onAlgorithmsChanged) {
            m_onAlgorithmsChanged();
        }
    } else {
        response->set_code(kPluginErrorRegistrationFailure);
        response->set_message("plugin_id not found");
    }
}

bool PluginRegService::VerifyPlugin(int port, const dcp::worker::v1::RegisterModelRequest& /*request*/)
{
    // 构建临时 Channel 到插件
    std::string endpoint = "127.0.0.1:" + std::to_string(port);

    brpc::Channel channel;
    brpc::ChannelOptions options;
    options.protocol = kBrpcProtocol;
    options.connect_timeout_ms = kPluginConnectTimeoutMs;
    options.timeout_ms = kPluginConnectTimeoutMs;
    options.max_retry = 0;

    if (channel.Init(endpoint.c_str(), &options) != 0) {
        ERRLOG("PluginRegService: failed to init channel to %s for handshake", endpoint.c_str());
        return false;
    }

    dcp::plugin::v1::PluginRuntimeService_Stub stub(&channel);

    // 轮询 Handshake（插件可能刚启动，稍等片刻）
    for (int attempt = 0; attempt < 10; ++attempt) {
        if (DoHandshakeRpc(stub, kPluginProtocolVersion, 2000)) {
            return true;  // Handshake 成功
        }
    }

    ERRLOG("PluginRegService: handshake failed for %s after retries", endpoint.c_str());
    return false;
}

}  // namespace dcp
