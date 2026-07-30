/**
 * @file PluginHostService.cpp
 * @brief 模型管理插件的 brpc 服务实现
 */

#include "PluginHostService.h"

#include <cstdint>
#include <utility>

#include <brpc/closure_guard.h>

#include "Identity/Uuid.h"
#include "Log/Log.h"
#include "plugins/PluginConstants.h"
#include "plugins/Core/Execution/PluginResultJson.h"

namespace dcp {

namespace {

void WriteOperationStatus(dcp::v1::OperationCode code, const std::string& message, dcp::v1::OperationStatus* status)
{
    status->set_code(code);
    status->set_message(message);
}

dcp::plugin::v1::ExecutionState ToProtoExecutionState(ExecutionState state)
{
    switch (state) {
        case ExecutionState::kPending:
            return dcp::plugin::v1::EXECUTION_STATE_PENDING;
        case ExecutionState::kRunning:
            return dcp::plugin::v1::EXECUTION_STATE_RUNNING;
        case ExecutionState::kSucceeded:
            return dcp::plugin::v1::EXECUTION_STATE_SUCCEEDED;
        case ExecutionState::kFailed:
            return dcp::plugin::v1::EXECUTION_STATE_FAILED;
    }
    return dcp::plugin::v1::EXECUTION_STATE_UNSPECIFIED;
}

}  // namespace

PluginHostService::PluginHostService(std::unique_ptr<IPlugin, DestroyPluginFunc> plugin, const PluginManifest& manifest,
                                     std::string routeKey, std::string instanceId, std::string metadataDigest)
    : m_plugin(std::move(plugin)),
      m_manifest(manifest),
      m_routeKey(std::move(routeKey)),
      m_instanceId(std::move(instanceId)),
      m_metadataDigest(std::move(metadataDigest))
{
    ExecutionStoreOptions executionOptions;
    executionOptions.maxConcurrency = static_cast<std::size_t>(m_manifest.maxConcurrency);
    executionOptions.maxQueueDepth = static_cast<std::size_t>(m_manifest.maxQueueDepth);
    executionOptions.maxPayloadBytes = m_manifest.maxPayloadBytes;
    m_executionStore = std::make_unique<ExecutionStore>(
        executionOptions, [this](const std::string& jobId, const std::string& payloadJson) {
            return ExecuteAsynchronously(jobId, payloadJson);
        });
}

void PluginHostService::Handshake(google::protobuf::RpcController* controller,
                                  const dcp::plugin::v1::PluginHandshakeRequest* request,
                                  dcp::plugin::v1::PluginHandshakeResponse* response, google::protobuf::Closure* done)
{
    (void)controller;
    brpc::ClosureGuard guard(done);

    if (request->protocol_version() != static_cast<std::uint32_t>(m_manifest.protocolVersion)) {
        WriteOperationStatus(dcp::v1::OPERATION_CODE_NOT_SUPPORTED,
                             "协议版本不匹配：收到 " + std::to_string(request->protocol_version()) + "，期望 " +
                                 std::to_string(m_manifest.protocolVersion),
                             response->mutable_status());
        return;
    }

    // 优先使用 IPlugin::GetManifest() 中的运行时信息
    const PluginManifest& runtimeManifest = m_plugin->GetManifest();

    WriteOperationStatus(dcp::v1::OPERATION_CODE_OK, "Handshake 成功", response->mutable_status());
    response->set_protocol_version(m_manifest.protocolVersion);
    response->set_route_key(m_routeKey);
    response->set_instance_id(m_instanceId);
    response->set_plugin_version(runtimeManifest.pluginVersion);
    response->set_metadata_digest(m_metadataDigest);
}

void PluginHostService::CalculateExecution(google::protobuf::RpcController* controller,
                                           const dcp::plugin::v1::CalculateExecutionRequest* request,
                                           dcp::plugin::v1::CalculateExecutionResponse* response,
                                           google::protobuf::Closure* done)
{
    (void)controller;
    brpc::ClosureGuard guard(done);

    if (request->route_key() != m_routeKey || request->instance_id() != m_instanceId) {
        WriteOperationStatus(dcp::v1::OPERATION_CODE_NOT_FOUND, "instance_id 不匹配", response->mutable_status());
        return;
    }
    if (request->payload_json().size() > m_manifest.maxPayloadBytes) {
        WriteOperationStatus(dcp::v1::OPERATION_CODE_INVALID_ARGUMENT, "请求载荷超过插件限制",
                             response->mutable_status());
        return;
    }
    if (!AcquireExecutionSlot()) {
        WriteOperationStatus(dcp::v1::OPERATION_CODE_UNAVAILABLE, "插件执行队列已满", response->mutable_status());
        return;
    }
    struct ExecutionSlotGuard
    {
        PluginHostService* service;
        ~ExecutionSlotGuard() { service->ReleaseExecutionSlot(); }
    } executionSlotGuard{this};

    if (m_manifest.algorithms.empty()) {
        WriteOperationStatus(dcp::v1::OPERATION_CODE_NOT_SUPPORTED, "插件未声明算法", response->mutable_status());
        return;
    }
    const std::string& effectiveAlgorithm = m_manifest.algorithms.front();

    // protobuf → ExecutionContext
    ExecutionContext ctx;
    ctx.requestId = "req-" + GenerateUuidV4();
    ctx.algorithm = effectiveAlgorithm;
    ctx.payloadJson = request->payload_json();
    ctx.timeoutMs = m_manifest.defaultTimeoutMs;

    ExecutionResult execResult;
    int rc = 0;
    try {
        rc = m_plugin->Execute(ctx, &execResult);
    } catch (const std::exception& error) {
        WriteOperationStatus(dcp::v1::OPERATION_CODE_INTERNAL_ERROR, "插件执行异常", response->mutable_status());
        ERRLOG("插件执行异常: %s", error.what());
        return;
    } catch (...) {
        WriteOperationStatus(dcp::v1::OPERATION_CODE_INTERNAL_ERROR, "插件执行发生未知异常",
                             response->mutable_status());
        ERRLOG("插件执行发生未知异常");
        return;
    }
    if (rc != 0 && execResult.code == 0) {
        execResult.code = rc;
    }
    const size_t maxResultBytes = static_cast<size_t>(m_manifest.maxResultSizeMb) * 1024 * 1024;
    if (execResult.result.size() > maxResultBytes) {
        WriteOperationStatus(dcp::v1::OPERATION_CODE_INTERNAL_ERROR, "插件结果超过大小限制",
                             response->mutable_status());
        return;
    }

    if (execResult.code != 0) {
        WriteOperationStatus(dcp::v1::OPERATION_CODE_INTERNAL_ERROR, execResult.message, response->mutable_status());
        return;
    }

    google::protobuf::Struct parsedResult;
    if (!ParsePluginResultJson(execResult.result, &parsedResult)) {
        WriteOperationStatus(dcp::v1::OPERATION_CODE_INTERNAL_ERROR, "插件结果必须为 JSON object",
                             response->mutable_status());
        return;
    }

    WriteOperationStatus(dcp::v1::OPERATION_CODE_OK, execResult.message, response->mutable_status());
    response->mutable_result()->CopyFrom(parsedResult);
}

void PluginHostService::StartExecution(google::protobuf::RpcController* controller,
                                       const dcp::plugin::v1::StartExecutionRequest* request,
                                       dcp::plugin::v1::StartExecutionResponse* response,
                                       google::protobuf::Closure* done)
{
    (void)controller;
    brpc::ClosureGuard guard(done);

    if (request->route_key() != m_routeKey || request->instance_id() != m_instanceId) {
        WriteOperationStatus(dcp::v1::OPERATION_CODE_NOT_FOUND, "instance_id 不匹配", response->mutable_status());
        return;
    }

    const ExecutionStartResult startResult = m_executionStore->Start(request->job_id(), request->payload_json());
    switch (startResult.status) {
        case ExecutionStartStatus::kStarted:
        case ExecutionStartStatus::kExisting:
            WriteOperationStatus(dcp::v1::OPERATION_CODE_OK, startResult.message, response->mutable_status());
            return;
        case ExecutionStartStatus::kConflict:
            WriteOperationStatus(dcp::v1::OPERATION_CODE_ALREADY_EXISTS, startResult.message,
                                 response->mutable_status());
            return;
        case ExecutionStartStatus::kQueueFull:
            WriteOperationStatus(dcp::v1::OPERATION_CODE_UNAVAILABLE, startResult.message, response->mutable_status());
            return;
        case ExecutionStartStatus::kInvalid:
            WriteOperationStatus(dcp::v1::OPERATION_CODE_INVALID_ARGUMENT, startResult.message,
                                 response->mutable_status());
            return;
    }
}

void PluginHostService::GetExecution(google::protobuf::RpcController* controller,
                                     const dcp::plugin::v1::GetExecutionRequest* request,
                                     dcp::plugin::v1::GetExecutionResponse* response, google::protobuf::Closure* done)
{
    (void)controller;
    brpc::ClosureGuard guard(done);

    if (request->route_key() != m_routeKey || request->instance_id() != m_instanceId) {
        WriteOperationStatus(dcp::v1::OPERATION_CODE_NOT_FOUND, "instance_id 不匹配", response->mutable_status());
        return;
    }

    const std::optional<ExecutionSnapshot> snapshot = m_executionStore->Get(request->job_id());
    if (!snapshot.has_value()) {
        WriteOperationStatus(dcp::v1::OPERATION_CODE_NOT_FOUND, "Execution 不存在", response->mutable_status());
        return;
    }

    WriteOperationStatus(dcp::v1::OPERATION_CODE_OK, snapshot->errorMessage, response->mutable_status());
    response->set_job_id(snapshot->jobId);
    response->set_state(ToProtoExecutionState(snapshot->state));
    response->set_progress_percent(snapshot->progressPercent);
    if (snapshot->state == ExecutionState::kSucceeded) {
        response->mutable_result()->CopyFrom(snapshot->result);
    }
}

ExecutionOutcome PluginHostService::ExecuteAsynchronously(const std::string& jobId, const std::string& payloadJson)
{
    (void)jobId;
    dcp::plugin::v1::CalculateExecutionRequest request;
    request.set_route_key(m_routeKey);
    request.set_instance_id(m_instanceId);
    request.set_payload_json(payloadJson);

    dcp::plugin::v1::CalculateExecutionResponse response;
    CalculateExecution(nullptr, &request, &response, nullptr);

    ExecutionOutcome outcome;
    if (response.status().code() != dcp::v1::OPERATION_CODE_OK || !response.has_result()) {
        outcome.errorMessage = response.status().message().empty() ? "插件执行失败" : response.status().message();
        return outcome;
    }
    outcome.success = true;
    outcome.result.CopyFrom(response.result());
    return outcome;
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
    return true;
}

void PluginHostService::ReleaseExecutionSlot()
{
    std::lock_guard<std::mutex> lock(m_executionMutex);
    --m_activeExecutions;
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
        WriteOperationStatus(dcp::v1::OPERATION_CODE_OK, "Plugin 健康", response->mutable_status());
    } else {
        WriteOperationStatus(dcp::v1::OPERATION_CODE_UNAVAILABLE, "Plugin 不健康", response->mutable_status());
    }
}

}  // namespace dcp
