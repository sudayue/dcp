/**
 * @file PluginHostService.cpp
 * @brief 模型管理插件的 brpc 服务实现
 */

#include "PluginHostService.h"

#include <chrono>

#include <brpc/closure_guard.h>

#include "plugins/PluginResultJson.h"
#include "plugins/PluginConstants.h"
#include "Observability/PluginMetrics.h"
#include "Log/Log.h"

namespace dcp {

PluginHostService::PluginHostService(std::unique_ptr<IPlugin, DestroyPluginFunc> plugin, const PluginManifest& manifest,
                                     std::string instanceId, std::string metadataDigest)
    : m_plugin(std::move(plugin)),
      m_manifest(manifest),
      m_instanceId(std::move(instanceId)),
      m_metadataDigest(std::move(metadataDigest))
{
}

void PluginHostService::Handshake(google::protobuf::RpcController* controller,
                                  const dcp::plugin::v1::PluginHandshakeRequest* request,
                                  dcp::plugin::v1::PluginHandshakeResponse* response, google::protobuf::Closure* done)
{
    (void)controller;
    brpc::ClosureGuard guard(done);

    if (request->protocol_version() != m_manifest.protocolVersion) {
        response->set_code(kPluginErrorProtocolMismatch);
        response->set_message("协议版本不匹配：收到 " + std::to_string(request->protocol_version()) + "，期望 " +
                              std::to_string(m_manifest.protocolVersion));
        return;
    }

    // 优先使用 IPlugin::GetManifest() 中的运行时信息
    const PluginManifest& runtimeManifest = m_plugin->GetManifest();

    response->set_code(kPluginErrorOk);
    response->set_protocol_version(m_manifest.protocolVersion);
    response->set_plugin_id(runtimeManifest.pluginId);
    response->set_plugin_version(runtimeManifest.pluginVersion);
    response->set_instance_id(m_instanceId);
    response->set_metadata_digest(m_metadataDigest);
    for (const auto& algorithm : runtimeManifest.algorithms) {
        response->add_algorithms(algorithm);
    }
}

void PluginHostService::Execute(google::protobuf::RpcController* controller,
                                const dcp::plugin::v1::PluginExecuteRequest* request,
                                dcp::plugin::v1::PluginExecuteResponse* response, google::protobuf::Closure* done)
{
    (void)controller;
    brpc::ClosureGuard guard(done);

    if (request->payload_json().size() > m_manifest.maxPayloadBytes) {
        response->set_code(kPluginErrorMissingParam);
        response->set_message("请求载荷超过插件限制");
        return;
    }
    if (!AcquireExecutionSlot()) {
        PluginMetrics::Instance().RecordQueueRejected();
        response->set_code(kPluginErrorAlgorithmRuntime);
        response->set_message("插件执行队列已满");
        return;
    }
    struct ExecutionSlotGuard
    {
        PluginHostService* service;
        ~ExecutionSlotGuard() { service->ReleaseExecutionSlot(); }
    } executionSlotGuard{this};
    const auto executionStartedAt = std::chrono::steady_clock::now();

    // 如果 algorithm 为空，自动使用 manifest 中第一个算法
    std::string effectiveAlgorithm = request->algorithm();
    if (effectiveAlgorithm.empty() && !m_manifest.algorithms.empty()) {
        effectiveAlgorithm = m_manifest.algorithms[0];
    }

    INFOLOG("request_id=%s plugin_id=%s algorithm=%s (effective=%s)", request->request_id().c_str(),
            request->plugin_id().c_str(), request->algorithm().c_str(), effectiveAlgorithm.c_str());

    // 校验算法名
    auto it = std::find(m_manifest.algorithms.begin(), m_manifest.algorithms.end(), effectiveAlgorithm);
    if (it == m_manifest.algorithms.end()) {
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
    int rc = 0;
    try {
        rc = m_plugin->Execute(ctx, &execResult);
    } catch (const std::exception& error) {
        PluginMetrics::Instance().RecordExecutionError();
        response->set_code(kPluginErrorAlgorithmRuntime);
        response->set_message("插件执行异常");
        ERRLOG("插件执行异常: %s", error.what());
        return;
    } catch (...) {
        PluginMetrics::Instance().RecordExecutionError();
        response->set_code(kPluginErrorAlgorithmRuntime);
        response->set_message("插件执行发生未知异常");
        ERRLOG("插件执行发生未知异常");
        return;
    }
    if (rc != 0 && execResult.code == 0) {
        execResult.code = rc;
    }
    const auto executionLatency =
        std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - executionStartedAt);
    PluginMetrics::Instance().RecordExecutionLatency(executionLatency.count());
    const size_t maxResultBytes = static_cast<size_t>(m_manifest.maxResultSizeMb) * 1024 * 1024;
    if (execResult.result.size() > maxResultBytes) {
        PluginMetrics::Instance().RecordExecutionError();
        response->set_code(kPluginErrorAlgorithmRuntime);
        response->set_message("插件结果超过大小限制");
        return;
    }
    if (execResult.code != 0) {
        PluginMetrics::Instance().RecordExecutionError();
    }

    if (execResult.code != 0) {
        response->set_code(execResult.code);
        response->set_message(execResult.message);
        return;
    }

    google::protobuf::Struct parsedResult;
    if (!ParsePluginResultJson(execResult.result, &parsedResult)) {
        PluginMetrics::Instance().RecordExecutionError();
        response->set_code(kPluginErrorAlgorithmOutput);
        response->set_message("插件结果必须为 JSON object");
        return;
    }

    response->set_code(kPluginErrorOk);
    response->set_message(execResult.message);
    response->mutable_result()->mutable_result()->CopyFrom(parsedResult);
}

bool PluginHostService::AcquireExecutionSlot()
{
    std::unique_lock<std::mutex> lock(m_executionMutex);
    if (m_activeExecutions >= static_cast<size_t>(m_manifest.maxConcurrency)) {
        if (m_waitingExecutions >= static_cast<size_t>(m_manifest.maxQueueDepth)) {
            return false;
        }
        ++m_waitingExecutions;
        m_executionCondition.wait(
            lock, [this]() { return m_activeExecutions < static_cast<size_t>(m_manifest.maxConcurrency); });
        --m_waitingExecutions;
    }
    ++m_activeExecutions;
    PluginMetrics::Instance().SetInflightExecutions(static_cast<std::int64_t>(m_activeExecutions));
    return true;
}

void PluginHostService::ReleaseExecutionSlot()
{
    std::lock_guard<std::mutex> lock(m_executionMutex);
    --m_activeExecutions;
    PluginMetrics::Instance().SetInflightExecutions(static_cast<std::int64_t>(m_activeExecutions));
    m_executionCondition.notify_one();
}

void PluginHostService::HealthCheck(google::protobuf::RpcController* controller,
                                    const dcp::plugin::v1::PluginHealthCheckRequest* request,
                                    dcp::plugin::v1::PluginHealthCheckResponse* response,
                                    google::protobuf::Closure* done)
{
    (void)controller;
    (void)request;
    brpc::ClosureGuard guard(done);

    bool isHealthy = false;
    try {
        isHealthy = m_plugin->IsHealthy();
    } catch (const std::exception& error) {
        ERRLOG("插件健康检查异常: %s", error.what());
    } catch (...) {
        ERRLOG("插件健康检查发生未知异常");
    }
    if (isHealthy) {
        response->set_code(kPluginErrorOk);
    } else {
        response->set_code(kPluginErrorBusinessError);
        response->set_message("plugin unhealthy");
    }
}

}  // namespace dcp
