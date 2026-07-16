/**
 * @file ModelManagerService.cpp
 * @brief ModelManager 的 PluginRuntimeService 实现
 */

#include "ModelManagerService.h"

#include <chrono>
#include <string>

#include <brpc/closure_guard.h>

#include "plugins/PluginResultJson.h"
#include "plugins/PluginConstants.h"
#include "Observability/PluginMetrics.h"
#include "Log/Log.h"

namespace dcp {

ModelManagerService::ModelManagerService(std::unique_ptr<ModelLoader> loader, std::string instanceId,
                                         std::string metadataDigest)
    : m_loader(std::move(loader)),
      m_pluginId(m_loader->GetPluginId()),
      m_pluginVersion(m_loader->GetVersion()),
      m_modelInfoJson(m_loader->GetModelInfoJson()),
      m_catalogId(m_loader->GetCatalogId()),
      m_algorithms(m_loader->GetAlgorithms()),
      m_instanceId(std::move(instanceId)),
      m_metadataDigest(std::move(metadataDigest))
{
}

void ModelManagerService::Handshake(google::protobuf::RpcController* controller,
                                    const dcp::plugin::v1::PluginHandshakeRequest* request,
                                    dcp::plugin::v1::PluginHandshakeResponse* response, google::protobuf::Closure* done)
{
    (void)controller;
    brpc::ClosureGuard guard(done);

    if (request->protocol_version() != kPluginProtocolVersion) {
        response->set_code(kPluginErrorProtocolMismatch);
        response->set_message("协议版本不匹配：收到 " + std::to_string(request->protocol_version()) + "，期望 " +
                              std::to_string(kPluginProtocolVersion));
        return;
    }

    response->set_code(kPluginErrorOk);
    response->set_protocol_version(kPluginProtocolVersion);
    response->set_plugin_id(m_pluginId);
    response->set_plugin_version(m_pluginVersion);
    response->set_instance_id(m_instanceId);
    response->set_metadata_digest(m_metadataDigest);
    for (const auto& algo : m_algorithms) {
        response->add_algorithms(algo);
    }
}

void ModelManagerService::Execute(google::protobuf::RpcController* controller,
                                  const dcp::plugin::v1::PluginExecuteRequest* request,
                                  dcp::plugin::v1::PluginExecuteResponse* response, google::protobuf::Closure* done)
{
    (void)controller;
    brpc::ClosureGuard guard(done);

    std::string effectiveAlgorithm = request->algorithm();
    if (effectiveAlgorithm.empty() && !m_algorithms.empty()) {
        effectiveAlgorithm = m_algorithms[0];
    }

    INFOLOG("request_id=%s plugin_id=%s algorithm=%s (effective=%s)", request->request_id().c_str(),
            request->plugin_id().c_str(), request->algorithm().c_str(), effectiveAlgorithm.c_str());

    bool algoValid = std::find(m_algorithms.begin(), m_algorithms.end(), effectiveAlgorithm) != m_algorithms.end();
    if (!algoValid) {
        response->set_code(kPluginErrorUnknownAlgorithm);
        response->set_message("unknown algorithm: " + effectiveAlgorithm);
        return;
    }

    if (request->payload_json().empty()) {
        response->set_code(kPluginErrorMissingParam);
        response->set_message("payload_json is required");
        return;
    }
    if (request->payload_json().size() > m_loader->GetMaxPayloadBytes()) {
        response->set_code(kPluginErrorMissingParam);
        response->set_message("请求载荷超过插件限制");
        return;
    }

    INFOLOG("algorithm=%s request_id=%s payload_len=%zu", effectiveAlgorithm.c_str(), request->request_id().c_str(),
            request->payload_json().size());

    std::string output;
    int rc = 0;
    const auto executionStartedAt = std::chrono::steady_clock::now();
    try {
        rc = m_loader->Execute(request->payload_json(), output);
    } catch (const std::exception& error) {
        PluginMetrics::Instance().RecordExecutionError();
        response->set_code(kPluginErrorAlgorithmRuntime);
        response->set_message("模型执行异常");
        ERRLOG("模型执行异常: %s", error.what());
        return;
    } catch (...) {
        PluginMetrics::Instance().RecordExecutionError();
        response->set_code(kPluginErrorAlgorithmRuntime);
        response->set_message("模型执行发生未知异常");
        ERRLOG("模型执行发生未知异常");
        return;
    }
    const auto executionLatency =
        std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - executionStartedAt);
    PluginMetrics::Instance().RecordExecutionLatency(executionLatency.count());
    if (rc != 0) {
        PluginMetrics::Instance().RecordExecutionError();
        response->set_code(kPluginErrorAlgorithmRuntime);
        response->set_message("algorithm returned error code " + std::to_string(rc));
        return;
    }

    google::protobuf::Struct parsedResult;
    if (!ParsePluginResultJson(output, &parsedResult)) {
        PluginMetrics::Instance().RecordExecutionError();
        response->set_code(kPluginErrorAlgorithmOutput);
        response->set_message("模型结果必须为 JSON object");
        return;
    }

    response->set_code(kPluginErrorOk);
    response->set_message("ok");
    response->mutable_result()->mutable_result()->CopyFrom(parsedResult);

    INFOLOG("Execute succeeded: algorithm=%s", effectiveAlgorithm.c_str());
}

void ModelManagerService::HealthCheck(google::protobuf::RpcController* controller,
                                      const dcp::plugin::v1::PluginHealthCheckRequest* request,
                                      dcp::plugin::v1::PluginHealthCheckResponse* response,
                                      google::protobuf::Closure* done)
{
    (void)controller;
    (void)request;
    brpc::ClosureGuard guard(done);

    if (m_loader->IsHealthy()) {
        response->set_code(kPluginErrorOk);
    } else {
        response->set_code(kPluginErrorBusinessError);
        response->set_message("模型健康检查失败");
    }
}

}  // namespace dcp
