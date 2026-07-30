/**
 * @file ModelHostService.cpp
 * @brief ModelHost 的 PluginRuntimeService 实现
 */

#include "ModelHostService.h"

#include <exception>
#include <optional>
#include <string>
#include <utility>

#include <brpc/closure_guard.h>

#include "plugins/Core/Execution/PluginResultJson.h"
#include "plugins/PluginConstants.h"
#include "Log/Log.h"

namespace dcp {

namespace {

/**
 * @brief 写入统一操作状态
 * @param code 操作状态码
 * @param message 状态说明
 * @param status 待写入的状态对象
 */
void WriteOperationStatus(dcp::v1::OperationCode code, const std::string& message, dcp::v1::OperationStatus* status)
{
    status->set_code(code);
    status->set_message(message);
}

/**
 * @brief 将执行存储状态转换为 RPC 枚举
 * @param state 执行存储状态
 * @return 对应的 RPC 执行状态
 */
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

ModelHostService::ModelHostService(std::unique_ptr<ModelLoader> loader, std::int64_t pluginId, std::string instanceId,
                                   std::string metadataDigest)
    : m_loader(std::move(loader)),
      m_routeKey("model/" + std::to_string(pluginId)),
      m_pluginVersion(m_loader->GetRuntimeVersion()),
      m_algorithms(m_loader->GetAlgorithms()),
      m_instanceId(std::move(instanceId)),
      m_metadataDigest(std::move(metadataDigest))
{
    ExecutionStoreOptions executionOptions;
    executionOptions.maxConcurrency = m_loader->GetMaxConcurrency();
    executionOptions.maxQueueDepth = m_loader->GetMaxQueueDepth();
    executionOptions.maxPayloadBytes = m_loader->GetMaxPayloadBytes();
    m_executionStore = std::make_unique<ExecutionStore>(
        executionOptions, [this](const std::string& jobId, const std::string& payloadJson) {
            return ExecuteAsynchronously(jobId, payloadJson);
        });
}

bool ModelHostService::ValidateInstance(const std::string& routeKey, const std::string& instanceId,
                                        dcp::v1::OperationStatus* status) const
{
    if (routeKey == m_routeKey && instanceId == m_instanceId) {
        return true;
    }
    WriteOperationStatus(dcp::v1::OPERATION_CODE_NOT_FOUND, "instance_id 不匹配", status);
    return false;
}

void ModelHostService::Handshake(google::protobuf::RpcController* controller,
                                 const dcp::plugin::v1::PluginHandshakeRequest* request,
                                 dcp::plugin::v1::PluginHandshakeResponse* response, google::protobuf::Closure* done)
{
    (void)controller;
    brpc::ClosureGuard guard(done);

    if (request->protocol_version() != kPluginProtocolVersion) {
        WriteOperationStatus(dcp::v1::OPERATION_CODE_NOT_SUPPORTED,
                             "协议版本不匹配：收到 " + std::to_string(request->protocol_version()) + "，期望 " +
                                 std::to_string(kPluginProtocolVersion),
                             response->mutable_status());
        return;
    }

    WriteOperationStatus(dcp::v1::OPERATION_CODE_OK, "Handshake 成功", response->mutable_status());
    response->set_protocol_version(kPluginProtocolVersion);
    response->set_route_key(m_routeKey);
    response->set_instance_id(m_instanceId);
    response->set_plugin_version(m_pluginVersion);
    response->set_metadata_digest(m_metadataDigest);
}

void ModelHostService::CalculateExecution(google::protobuf::RpcController* controller,
                                          const dcp::plugin::v1::CalculateExecutionRequest* request,
                                          dcp::plugin::v1::CalculateExecutionResponse* response,
                                          google::protobuf::Closure* done)
{
    (void)controller;
    brpc::ClosureGuard guard(done);

    if (!ValidateInstance(request->route_key(), request->instance_id(), response->mutable_status())) {
        return;
    }
    if (m_algorithms.empty()) {
        WriteOperationStatus(dcp::v1::OPERATION_CODE_NOT_SUPPORTED, "模型未声明算法", response->mutable_status());
        return;
    }
    const std::string& effectiveAlgorithm = m_algorithms.front();

    if (request->payload_json().empty()) {
        WriteOperationStatus(dcp::v1::OPERATION_CODE_INVALID_ARGUMENT, "payload_json 不能为空",
                             response->mutable_status());
        return;
    }
    if (request->payload_json().size() > m_loader->GetMaxPayloadBytes()) {
        WriteOperationStatus(dcp::v1::OPERATION_CODE_INVALID_ARGUMENT, "请求载荷超过插件限制",
                             response->mutable_status());
        return;
    }

    INFOLOG("algorithm=%s payload_len=%zu", effectiveAlgorithm.c_str(), request->payload_json().size());

    std::string output;
    int executionResult = 0;
    try {
        executionResult = m_loader->Execute(request->payload_json(), output);
    } catch (const std::exception& error) {
        WriteOperationStatus(dcp::v1::OPERATION_CODE_INTERNAL_ERROR, "模型执行异常", response->mutable_status());
        ERRLOG("模型执行异常: %s", error.what());
        return;
    } catch (...) {
        WriteOperationStatus(dcp::v1::OPERATION_CODE_INTERNAL_ERROR, "模型执行发生未知异常",
                             response->mutable_status());
        ERRLOG("模型执行发生未知异常");
        return;
    }
    if (executionResult != 0) {
        WriteOperationStatus(dcp::v1::OPERATION_CODE_INTERNAL_ERROR,
                             "算法返回错误码 " + std::to_string(executionResult), response->mutable_status());
        return;
    }

    google::protobuf::Struct parsedResult;
    if (!ParsePluginResultJson(output, &parsedResult)) {
        WriteOperationStatus(dcp::v1::OPERATION_CODE_INTERNAL_ERROR, "模型结果必须为 JSON object",
                             response->mutable_status());
        return;
    }

    WriteOperationStatus(dcp::v1::OPERATION_CODE_OK, "ok", response->mutable_status());
    response->mutable_result()->CopyFrom(parsedResult);

    INFOLOG("Execute succeeded: algorithm=%s", effectiveAlgorithm.c_str());
}

void ModelHostService::StartExecution(google::protobuf::RpcController* controller,
                                      const dcp::plugin::v1::StartExecutionRequest* request,
                                      dcp::plugin::v1::StartExecutionResponse* response,
                                      google::protobuf::Closure* done)
{
    (void)controller;
    brpc::ClosureGuard guard(done);

    if (!ValidateInstance(request->route_key(), request->instance_id(), response->mutable_status())) {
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

void ModelHostService::GetExecution(google::protobuf::RpcController* controller,
                                    const dcp::plugin::v1::GetExecutionRequest* request,
                                    dcp::plugin::v1::GetExecutionResponse* response, google::protobuf::Closure* done)
{
    (void)controller;
    brpc::ClosureGuard guard(done);

    if (!ValidateInstance(request->route_key(), request->instance_id(), response->mutable_status())) {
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

ExecutionOutcome ModelHostService::ExecuteAsynchronously(const std::string& jobId, const std::string& payloadJson)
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
        outcome.errorMessage = response.status().message().empty() ? "模型执行失败" : response.status().message();
        return outcome;
    }
    outcome.success = true;
    outcome.result.CopyFrom(response.result());
    return outcome;
}

void ModelHostService::HealthCheck(google::protobuf::RpcController* controller,
                                   const dcp::plugin::v1::PluginHealthCheckRequest* request,
                                   dcp::plugin::v1::PluginHealthCheckResponse* response,
                                   google::protobuf::Closure* done)
{
    (void)controller;
    (void)request;
    brpc::ClosureGuard guard(done);

    if (m_loader->IsHealthy()) {
        WriteOperationStatus(dcp::v1::OPERATION_CODE_OK, "模型健康", response->mutable_status());
    } else {
        WriteOperationStatus(dcp::v1::OPERATION_CODE_UNAVAILABLE, "模型健康检查失败", response->mutable_status());
    }
}

}  // namespace dcp
