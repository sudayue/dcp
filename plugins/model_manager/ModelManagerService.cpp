/**
 * @file ModelManagerService.cpp
 * @brief 模型管理插件的 brpc 服务实现
 */

#include "ModelManagerService.h"

#include <brpc/closure_guard.h>

#include "plugin/PluginConstants.h"
#include "utils/log.h"

namespace dcp {

ModelManagerService::ModelManagerService(std::unique_ptr<IPlugin, DestroyPluginFunc> plugin,
                                     const PluginManifest& manifest)
    : m_plugin(std::move(plugin))
    , m_manifest(manifest) {}

void ModelManagerService::Handshake(google::protobuf::RpcController* controller,
                                  const dcp::plugin::v1::PluginHandshakeRequest* request,
                                  dcp::plugin::v1::PluginHandshakeResponse* response,
                                  google::protobuf::Closure* done) {
    (void)controller;
    brpc::ClosureGuard guard(done);

    if (request->protocol_version() != m_manifest.protocolVersion) {
        response->set_code(kPluginErrorProtocolMismatch);
        response->set_message("protocol version mismatch: got " +
                              std::to_string(request->protocol_version()) +
                              ", expected " +
                              std::to_string(m_manifest.protocolVersion));
        return;
    }

    // 优先使用 IPlugin::GetManifest() 中的运行时信息
    const PluginManifest& runtimeManifest = m_plugin->GetManifest();

    response->set_code(kPluginErrorOk);
    response->set_protocol_version(m_manifest.protocolVersion);
    response->set_plugin_id(runtimeManifest.pluginId);
    response->set_plugin_version(runtimeManifest.pluginVersion);
    for (const auto& algorithm : runtimeManifest.algorithms) {
        response->add_algorithms(algorithm);
    }
}

void ModelManagerService::Execute(google::protobuf::RpcController* controller,
                                const dcp::plugin::v1::PluginExecuteRequest* request,
                                dcp::plugin::v1::PluginExecuteResponse* response,
                                google::protobuf::Closure* done) {
    (void)controller;
    brpc::ClosureGuard guard(done);

    // 如果 algorithm 为空，自动使用 manifest 中第一个算法
    std::string effectiveAlgorithm = request->algorithm();
    if (effectiveAlgorithm.empty() && !m_manifest.algorithms.empty()) {
        effectiveAlgorithm = m_manifest.algorithms[0];
    }

    INFOLOG("ModelManagerService::Execute: request_id=%s plugin_id=%s algorithm=%s (effective=%s)",
            request->request_id().c_str(), request->plugin_id().c_str(),
            request->algorithm().c_str(), effectiveAlgorithm.c_str());

    // 校验算法名
    const auto& algorithms = m_manifest.algorithms;
    bool algoValid = false;
    for (const auto& algo : algorithms) {
        if (algo == effectiveAlgorithm) {
            algoValid = true;
            break;
        }
    }
    if (!algoValid) {
        response->set_code(kPluginErrorUnknownAlgorithm);
        response->set_message("unknown algorithm: " + effectiveAlgorithm);
        return;
    }

    // protobuf → ExecutionContext
    ExecutionContext ctx;
    ctx.requestId = request->request_id();
    ctx.algorithm = effectiveAlgorithm;
    ctx.payloadJson = request->payload_json();
    ctx.timeoutMs = request->timeout_ms();

    ExecutionResult execResult;
    const int rc = m_plugin->Execute(ctx, &execResult);
    if (rc != 0 && execResult.code == 0) {
        execResult.code = rc;
    }

    // ExecutionResult → protobuf
    response->set_code(execResult.code);
    response->set_message(execResult.message);

    response->mutable_result()->set_result(execResult.result);
}

void ModelManagerService::HealthCheck(google::protobuf::RpcController* controller,
                                    const dcp::plugin::v1::PluginHealthCheckRequest* request,
                                    dcp::plugin::v1::PluginHealthCheckResponse* response,
                                    google::protobuf::Closure* done) {
    (void)controller;
    (void)request;
    brpc::ClosureGuard guard(done);

    if (m_plugin->IsHealthy()) {
        response->set_code(kPluginErrorOk);
    } else {
        response->set_code(kPluginErrorBusinessError);
        response->set_message("plugin unhealthy");
    }
}

}  // namespace dcp
