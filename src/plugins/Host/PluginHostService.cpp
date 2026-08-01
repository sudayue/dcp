/**
 * @file PluginHostService.cpp
 * @brief 模型管理插件的 brpc 服务实现
 */

#include "PluginHostService.h"

#include <cstdint>
#include <utility>

#include <brpc/closure_guard.h>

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

PluginHostService::PluginHostService(std::unique_ptr<dcp::plugin::HostExecutor> executor, std::string instanceId)
    : m_executor(std::move(executor)),
      m_routeKey("host/" + std::to_string(m_executor->Descriptor().identity.pluginId)),
      m_instanceId(std::move(instanceId))
{
    ExecutionStoreOptions executionOptions;
    executionOptions.maxConcurrency = static_cast<std::size_t>(m_executor->MaxConcurrency());
    executionOptions.maxQueueDepth = static_cast<std::size_t>(m_executor->MaxQueueDepth());
    executionOptions.maxPayloadBytes = m_executor->MaxPayloadBytes();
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

    const int protocolVersion = m_executor->ProtocolVersion();
    if (request->protocol_version() != static_cast<std::uint32_t>(protocolVersion)) {
        WriteOperationStatus(dcp::v1::OPERATION_CODE_NOT_SUPPORTED,
                             "协议版本不匹配：收到 " + std::to_string(request->protocol_version()) + "，期望 " +
                                 std::to_string(protocolVersion),
                             response->mutable_status());
        return;
    }

    const auto& descriptor = m_executor->Descriptor();
    WriteOperationStatus(dcp::v1::OPERATION_CODE_OK, "Handshake 成功", response->mutable_status());
    response->set_protocol_version(protocolVersion);
    response->set_route_key(m_routeKey);
    response->set_instance_id(m_instanceId);
    response->set_plugin_version(m_executor->PluginVersion());
    response->set_metadata_digest(descriptor.contractDigest);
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

    const dcp::plugin::PluginExecuteResult executeResult = m_executor->Execute(request->payload_json());
    if (!executeResult.success) {
        WriteOperationStatus(dcp::v1::OPERATION_CODE_INTERNAL_ERROR,
                             executeResult.errorMessage.empty() ? "插件执行失败" : executeResult.errorMessage,
                             response->mutable_status());
        return;
    }

    google::protobuf::Struct parsedResult;
    if (!ParsePluginResultJson(executeResult.resultJson, &parsedResult)) {
        WriteOperationStatus(dcp::v1::OPERATION_CODE_INTERNAL_ERROR, "插件结果必须为 JSON object",
                             response->mutable_status());
        return;
    }

    WriteOperationStatus(dcp::v1::OPERATION_CODE_OK, "ok", response->mutable_status());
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

void PluginHostService::HealthCheck(google::protobuf::RpcController* controller,
                                    const dcp::plugin::v1::PluginHealthCheckRequest* request,
                                    dcp::plugin::v1::PluginHealthCheckResponse* response,
                                    google::protobuf::Closure* done)
{
    (void)controller;
    (void)request;
    brpc::ClosureGuard guard(done);

    std::string healthError;
    if (m_executor->Healthy(healthError)) {
        WriteOperationStatus(dcp::v1::OPERATION_CODE_OK, "Plugin 健康", response->mutable_status());
    } else {
        WriteOperationStatus(dcp::v1::OPERATION_CODE_UNAVAILABLE, "Plugin 不健康", response->mutable_status());
    }
}

}  // namespace dcp
