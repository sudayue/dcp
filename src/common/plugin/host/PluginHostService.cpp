/**
 * @file PluginHostService.cpp
 * @brief PluginHost 的 brpc 服务实现
 */

#include "PluginHostService.h"

#include <brpc/closure_guard.h>

#include "plugin/PluginConstants.h"

namespace dcp {

PluginHostService::PluginHostService(std::unique_ptr<IPlugin, DestroyPluginFunc> plugin,
                                     const PluginManifest& manifest)
    : m_plugin(std::move(plugin))
    , m_manifest(manifest) {}

void PluginHostService::Handshake(google::protobuf::RpcController* controller,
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

void PluginHostService::Execute(google::protobuf::RpcController* controller,
                                const dcp::plugin::v1::PluginExecuteRequest* request,
                                dcp::plugin::v1::PluginExecuteResponse* response,
                                google::protobuf::Closure* done) {
    (void)controller;
    brpc::ClosureGuard guard(done);

    // 校验算法名
    const auto& algorithms = m_manifest.algorithms;
    bool algoValid = false;
    for (const auto& algo : algorithms) {
        if (algo == request->algorithm()) {
            algoValid = true;
            break;
        }
    }
    if (!algoValid) {
        response->set_code(kPluginErrorUnknownAlgorithm);
        response->set_message("unknown algorithm: " + request->algorithm());
        return;
    }

    // protobuf → ExecutionContext
    ExecutionContext ctx;
    ctx.requestId = request->request_id();
    ctx.algorithm = request->algorithm();
    ctx.payloadJson = request->payload_json();
    ctx.timeoutMs = request->timeout_ms();
    ctx.outputDir = request->output_dir();

    ExecutionResult execResult;
    const int rc = m_plugin->Execute(ctx, &execResult);
    if (rc != 0 && execResult.code == 0) {
        execResult.code = rc;
    }

    // ExecutionResult → protobuf
    response->set_code(execResult.code);
    response->set_message(execResult.message);

    auto* result = response->mutable_result();
    if (execResult.resultType == "file_ref") {
        result->set_result_type(dcp::plugin::v1::AlgorithmResult::RESULT_TYPE_FILE_REF);
    } else if (execResult.resultType == "text") {
        result->set_result_type(dcp::plugin::v1::AlgorithmResult::RESULT_TYPE_TEXT);
    } else {
        result->set_result_type(dcp::plugin::v1::AlgorithmResult::RESULT_TYPE_JSON);
    }
    result->set_result_data(execResult.resultData);
    result->set_result_filename(execResult.resultFilename);
    result->set_result_path(execResult.resultPath);
}

void PluginHostService::HealthCheck(google::protobuf::RpcController* controller,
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
