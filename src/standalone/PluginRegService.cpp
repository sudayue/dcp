/**
 * @file PluginRegService.cpp
 * @brief Worker 侧插件注册服务实现
 */

#include "PluginRegService.h"

#include <brpc/channel.h>
#include <brpc/controller.h>
#include <brpc/closure_guard.h>

#include "ModelRegistry.h"
#include "plugin/PluginMetaStore.h"
#include "plugin/PluginConstants.h"
#include "plugin_runtime.pb.h"
#include "utils/log.h"

namespace dcp {

PluginRegService::PluginRegService(ModelRegistry* registry, PluginMetaStore* metaStore)
    : m_registry(registry), m_metaStore(metaStore) {}

void PluginRegService::RegisterModel(google::protobuf::RpcController* cntl,
                                     const dcp::standalone::v1::RegisterModelRequest* request,
                                     dcp::standalone::v1::RegisterModelResponse* response,
                                     google::protobuf::Closure* done)
{
    brpc::ClosureGuard doneGuard(done);

    if (!request) {
        response->set_code(kPluginErrorRegistrationFailure);
        response->set_message("null request");
        return;
    }

    const std::string& modelId = request->model_id();
    if (modelId.empty()) {
        response->set_code(kPluginErrorRegistrationFailure);
        response->set_message("model_id is required");
        return;
    }

    int port = request->port();
    if (port <= 0 || port > 65535) {
        WARNLOG("PluginRegService: invalid port %d from model_id=%s", port, modelId.c_str());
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

    // 注册到路由表
    if (!m_registry->Register(modelId, port, functions)) {
        response->set_code(kPluginErrorRegistrationFailure);
        response->set_message("model_id already registered");
        return;
    }

    // 注册元数据到 PluginMetaStore（如果有 model_info_json）
    if (m_metaStore && !request->model_info_json().empty()) {
        m_metaStore->Register(modelId, request->model_info_json());
    }

    response->set_code(0);
    response->set_message("ok");
    INFOLOG("PluginRegService: model registered — model_id=%s port=%d functions=%zu",
            modelId.c_str(), port, functions.size());
}

void PluginRegService::UnregisterModel(google::protobuf::RpcController* /*cntl*/,
                                       const dcp::standalone::v1::UnregisterModelRequest* request,
                                       dcp::standalone::v1::UnregisterModelResponse* response,
                                       google::protobuf::Closure* done)
{
    brpc::ClosureGuard doneGuard(done);

    if (!request) {
        response->set_code(kPluginErrorRegistrationFailure);
        response->set_message("null request");
        return;
    }

    if (m_registry->Unregister(request->model_id())) {
        // 同步清理元数据
        if (m_metaStore) {
            m_metaStore->Unregister(request->model_id());
        }
        response->set_code(0);
        response->set_message("ok");
    } else {
        response->set_code(kPluginErrorRegistrationFailure);
        response->set_message("model_id not found");
    }
}

bool PluginRegService::VerifyPlugin(int port, const dcp::standalone::v1::RegisterModelRequest& /*request*/)
{
    // 构建临时 Channel 到插件
    std::string endpoint = "127.0.0.1:" + std::to_string(port);

    brpc::Channel channel;
    brpc::ChannelOptions options;
    options.protocol = kPluginProtocol;
    options.connect_timeout_ms = kPluginConnectTimeoutMs;
    options.timeout_ms = kPluginConnectTimeoutMs;
    options.max_retry = 0;

    if (channel.Init(endpoint.c_str(), &options) != 0) {
        ERRLOG("PluginRegService: failed to init channel to %s for handshake", endpoint.c_str());
        return false;
    }

    dcp::plugin::v1::PluginRuntimeService_Stub stub(&channel);

    dcp::plugin::v1::PluginHandshakeRequest req;
    req.set_protocol_version(kPluginProtocolVersion);

    dcp::plugin::v1::PluginHandshakeResponse resp;
    brpc::Controller cntl;

    // 轮询 Handshake（插件可能刚启动，稍等片刻）
    for (int attempt = 0; attempt < 10; ++attempt) {
        cntl.Reset();
        cntl.set_timeout_ms(2000);
        stub.Handshake(&cntl, &req, &resp, nullptr);

        if (!cntl.Failed() && resp.code() == 0) {
            if (resp.protocol_version() != kPluginProtocolVersion) {
                WARNLOG("PluginRegService: protocol mismatch — expected=%d got=%d",
                        kPluginProtocolVersion, resp.protocol_version());
                return false;
            }
            return true;  // Handshake 成功
        }
    }

    ERRLOG("PluginRegService: handshake failed for %s after retries", endpoint.c_str());
    return false;
}

}  // namespace dcp
