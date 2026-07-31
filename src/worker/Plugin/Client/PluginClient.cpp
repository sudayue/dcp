/**
 * @file PluginClient.cpp
 * @brief PluginClient 实现
 */

#include "PluginClient.h"

#include <algorithm>
#include <cstdint>

#include <brpc/controller.h>

#include "Protocol/StructJson.h"

namespace dcp {
namespace {

constexpr char kBrpcProtocol[] = "baidu_std";

/**
 * @brief 将 Plugin 协议 ExecutionState 映射为内部 TaskExecutionState
 */
TaskExecutionState MapExecutionState(dcp::plugin::v1::ExecutionState state)
{
    switch (state) {
        case dcp::plugin::v1::EXECUTION_STATE_PENDING:
            return TaskExecutionState::kPending;
        case dcp::plugin::v1::EXECUTION_STATE_RUNNING:
            return TaskExecutionState::kRunning;
        case dcp::plugin::v1::EXECUTION_STATE_SUCCEEDED:
            return TaskExecutionState::kSucceeded;
        case dcp::plugin::v1::EXECUTION_STATE_FAILED:
            return TaskExecutionState::kFailed;
        case dcp::plugin::v1::EXECUTION_STATE_UNSPECIFIED:
        default:
            return TaskExecutionState::kUnspecified;
    }
}

/**
 * @brief 将协议 OperationCode 映射为内部 ResultCode
 */
ResultCode MapResultCode(dcp::v1::OperationCode code)
{
    switch (code) {
        case dcp::v1::OPERATION_CODE_OK:
            return ResultCode::kOk;
        case dcp::v1::OPERATION_CODE_INVALID_ARGUMENT:
            return ResultCode::kInvalidArgument;
        case dcp::v1::OPERATION_CODE_NOT_FOUND:
            return ResultCode::kNotFound;
        case dcp::v1::OPERATION_CODE_ALREADY_EXISTS:
            return ResultCode::kAlreadyExists;
        case dcp::v1::OPERATION_CODE_UNAVAILABLE:
            return ResultCode::kUnavailable;
        case dcp::v1::OPERATION_CODE_TIMEOUT:
            return ResultCode::kTimeout;
        case dcp::v1::OPERATION_CODE_INTERNAL_ERROR:
            return ResultCode::kInternalError;
        case dcp::v1::OPERATION_CODE_NOT_SUPPORTED:
            return ResultCode::kNotSupported;
        default:
            return ResultCode::kInternalError;
    }
}

}  // namespace

PluginClient::PluginClient(PluginChannelPool& channelPool) : m_channelPool(channelPool) {}

PluginRpcResult PluginClient::Handshake(const PluginRoute& route, std::chrono::milliseconds timeout,
                                        dcp::plugin::v1::PluginHandshakeResponse* response)
{
    brpc::Channel channel;
    brpc::ChannelOptions options;
    options.protocol = kBrpcProtocol;
    options.connect_timeout_ms = static_cast<int>(std::max<std::int64_t>(1, timeout.count()));
    options.timeout_ms = options.connect_timeout_ms;
    options.max_retry = 0;
    if (channel.Init(route.advertisedEndpoint.c_str(), &options) != 0) {
        return {false, "无法连接 Plugin 实例"};
    }
    dcp::plugin::v1::PluginRuntimeService_Stub stub(&channel);
    dcp::plugin::v1::PluginHandshakeRequest request;
    request.set_protocol_version(route.protocolVersion);
    request.set_expected_route_key(route.routeKey);
    request.set_expected_instance_id(route.instanceId);
    request.set_expected_plugin_version(route.pluginVersion);
    request.set_expected_metadata_digest(route.metadataDigest);
    brpc::Controller controller;
    controller.set_timeout_ms(static_cast<int>(std::max<std::int64_t>(1, timeout.count())));
    stub.Handshake(&controller, &request, response, nullptr);
    return ControllerResult(controller);
}

PluginCalculationResult PluginClient::CalculateExecution(const PluginRoute& route, const std::string& payloadJson)
{
    PluginRpcResult rpc;
    const auto channelEntry = GetChannel(route, &rpc);
    if (!channelEntry) {
        return {PluginInvocationStatus::kTransportFailure, {ResultCode::kUnavailable, rpc.errorMessage}, {}};
    }
    dcp::plugin::v1::CalculateExecutionRequest request;
    request.set_route_key(route.routeKey);
    request.set_instance_id(route.instanceId);
    request.set_payload_json(payloadJson);
    dcp::plugin::v1::CalculateExecutionResponse response;
    brpc::Controller controller;
    channelEntry->stub->CalculateExecution(&controller, &request, &response, nullptr);
    if (controller.Failed()) {
        return {PluginInvocationStatus::kTransportFailure, {ResultCode::kUnavailable, controller.ErrorText()}, {}};
    }
    const PluginInvocationStatus status =
        response.status().code() == dcp::v1::OPERATION_CODE_OK ? PluginInvocationStatus::kSucceeded
                                                                : PluginInvocationStatus::kRejected;
    return {status, {MapResultCode(response.status().code()), response.status().message()},
            StructToJsonString(response.result())};
}

PluginStartResult PluginClient::StartExecution(const PluginRoute& route, const std::string& jobId,
                                               const std::string& payloadJson)
{
    PluginRpcResult rpc;
    const auto channelEntry = GetChannel(route, &rpc);
    if (!channelEntry) {
        return {false, rpc.errorMessage, {}};
    }
    dcp::plugin::v1::StartExecutionRequest request;
    request.set_job_id(jobId);
    request.set_route_key(route.routeKey);
    request.set_instance_id(route.instanceId);
    request.set_payload_json(payloadJson);
    dcp::plugin::v1::StartExecutionResponse response;
    brpc::Controller controller;
    channelEntry->stub->StartExecution(&controller, &request, &response, nullptr);
    if (controller.Failed()) {
        return {false, controller.ErrorText(), {}};
    }
    return {true, {}, {MapResultCode(response.status().code()), response.status().message()}};
}

PluginQueryResult PluginClient::GetExecution(const PluginRoute& route, const std::string& jobId)
{
    PluginRpcResult rpc;
    const auto channelEntry = GetChannel(route, &rpc);
    if (!channelEntry) {
        return {false, rpc.errorMessage, {}, {}, TaskExecutionState::kUnspecified, 0, {}, {}};
    }
    dcp::plugin::v1::GetExecutionRequest request;
    request.set_job_id(jobId);
    request.set_route_key(route.routeKey);
    request.set_instance_id(route.instanceId);
    dcp::plugin::v1::GetExecutionResponse response;
    brpc::Controller controller;
    channelEntry->stub->GetExecution(&controller, &request, &response, nullptr);
    if (controller.Failed()) {
        return {false, controller.ErrorText(), {}, {}, TaskExecutionState::kUnspecified, 0, {}, {}};
    }
    PluginQueryResult result;
    result.rpcSucceeded = true;
    result.status = {MapResultCode(response.status().code()), response.status().message()};
    result.jobId = response.job_id();
    result.state = MapExecutionState(response.state());
    result.progressPercent = response.progress_percent();
    result.resultJson = StructToJsonString(response.result());
    if (result.state == TaskExecutionState::kFailed) {
        result.errorMessage = response.status().message();
    }
    return result;
}

PluginRpcResult PluginClient::HealthCheck(const PluginRoute& route, std::chrono::milliseconds timeout,
                                          dcp::plugin::v1::PluginHealthCheckResponse* response)
{
    PluginRpcResult result;
    const auto channelEntry = GetChannel(route, &result);
    if (!channelEntry) {
        return result;
    }
    dcp::plugin::v1::PluginHealthCheckRequest request;
    brpc::Controller controller;
    controller.set_timeout_ms(static_cast<int>(std::max<std::int64_t>(1, timeout.count())));
    channelEntry->stub->HealthCheck(&controller, &request, response, nullptr);
    return ControllerResult(controller);
}

std::shared_ptr<PluginChannelEntry> PluginClient::GetChannel(const PluginRoute& route, PluginRpcResult* result)
{
    auto channelEntry = m_channelPool.GetOrCreate(route);
    if (!channelEntry || !channelEntry->stub) {
        result->errorMessage = "无法连接 Plugin 实例";
        return nullptr;
    }
    return channelEntry;
}

PluginRpcResult PluginClient::ControllerResult(const brpc::Controller& controller)
{
    if (controller.Failed()) {
        return {false, controller.ErrorText()};
    }
    return {true, {}};
}

}  // namespace dcp
