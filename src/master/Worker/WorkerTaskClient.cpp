/**
 * @file WorkerTaskClient.cpp
 * @brief Master→Worker 具体 RPC 客户端实现
 */

#include "WorkerTaskClient.h"

#include <memory>
#include <mutex>

#include <brpc/controller.h>

#include "Log/Log.h"

namespace dcp {

WorkerTaskClient::WorkerTaskClient(const WorkerTaskClientOptions& options) : m_options(options) {}

brpc::Channel* WorkerTaskClient::GetChannel(const std::string& endpoint)
{
    if (endpoint.empty()) {
        return nullptr;
    }

    std::lock_guard<bthread::Mutex> lock(m_mutex);
    auto channelIterator = m_endpointChannels.find(endpoint);
    if (channelIterator != m_endpointChannels.end()) {
        return channelIterator->second.get();
    }

    auto channel = std::make_unique<brpc::Channel>();
    brpc::ChannelOptions channelOptions;
    channelOptions.connection_type = brpc::CONNECTION_TYPE_POOLED;
    channelOptions.hc_option.health_check_path = "/health";
    channelOptions.enable_circuit_breaker = true;
    channelOptions.connect_timeout_ms = m_options.connectTimeoutMs;
    channelOptions.timeout_ms = m_options.timeoutMs;
    channelOptions.max_retry = m_options.maxRetry;
    if (channel->Init(endpoint.c_str(), &channelOptions) != 0) {
        ERRLOG("无法初始化 Worker 直连 Channel: endpoint=%s", endpoint.c_str());
        return nullptr;
    }
    brpc::Channel* result = channel.get();
    m_endpointChannels.emplace(endpoint, std::move(channel));
    return result;
}

RouteJobDispatchResult WorkerTaskClient::StartTask(const StartTaskCommand& command)
{
    brpc::Channel* channel = GetChannel(command.target.endpoint);
    if (channel == nullptr) {
        return {dcp::v1::OPERATION_CODE_UNAVAILABLE, "无法连接选定的 Worker",
                WorkerCallFailureReason::kTransportFailure};
    }

    dcp::v1::WorkerExecutionService_Stub stub(channel);
    brpc::Controller controller;
    dcp::v1::StartTaskRequest request;
    request.set_job_id(command.jobId);
    request.set_route_key(command.routeKey);
    request.set_payload_json(command.payloadJson);
    request.set_expected_worker_instance_id(command.target.workerInstanceId);
    dcp::v1::StartTaskResponse response;
    stub.StartTask(&controller, &request, &response, nullptr);
    if (controller.Failed()) {
        return {dcp::v1::OPERATION_CODE_UNAVAILABLE, "Worker StartTask RPC 失败: " + controller.ErrorText(),
                WorkerCallFailureReason::kTransportFailure};
    }
    return {response.status().code(), response.status().message(),
            MapWorkerCallFailureReason(response.failure_reason(), response.status().code())};
}

RouteCalculationDispatchResult WorkerTaskClient::CalculateTask(const CalculateTaskCommand& command)
{
    brpc::Channel* channel = GetChannel(command.target.endpoint);
    if (channel == nullptr) {
        return {dcp::v1::OPERATION_CODE_UNAVAILABLE,
                "无法连接选定的 Worker",
                {},
                WorkerCallFailureReason::kTransportFailure};
    }

    dcp::v1::WorkerExecutionService_Stub stub(channel);
    brpc::Controller controller;
    dcp::v1::CalculateTaskRequest request;
    request.set_route_key(command.routeKey);
    request.set_payload_json(command.payloadJson);
    request.set_expected_worker_instance_id(command.target.workerInstanceId);
    dcp::v1::CalculateTaskResponse response;
    stub.CalculateTask(&controller, &request, &response, nullptr);
    if (controller.Failed()) {
        return {dcp::v1::OPERATION_CODE_UNAVAILABLE,
                "Worker CalculateTask RPC 失败: " + controller.ErrorText(),
                {},
                WorkerCallFailureReason::kTransportFailure};
    }

    RouteCalculationDispatchResult result;
    result.code = response.status().code();
    result.message = response.status().message();
    result.result.CopyFrom(response.result());
    result.failureReason = MapWorkerCallFailureReason(response.failure_reason(), response.status().code());
    return result;
}

RefreshTaskResult WorkerTaskClient::GetTask(const GetTaskCommand& command)
{
    RefreshTaskResult result;
    brpc::Channel* channel = GetChannel(command.target.endpoint);
    if (channel == nullptr) {
        result.code = dcp::v1::OPERATION_CODE_UNAVAILABLE;
        result.message = "无法连接选定的 Worker";
        result.failureReason = WorkerCallFailureReason::kTransportFailure;
        return result;
    }

    dcp::v1::WorkerExecutionService_Stub stub(channel);
    brpc::Controller controller;
    controller.set_timeout_ms(m_options.getTaskTimeoutMs);
    dcp::v1::GetTaskRequest request;
    request.set_job_id(command.jobId);
    request.set_expected_worker_instance_id(command.target.workerInstanceId);
    dcp::v1::GetTaskResponse response;
    stub.GetTask(&controller, &request, &response, nullptr);
    if (controller.Failed()) {
        result.code = dcp::v1::OPERATION_CODE_UNAVAILABLE;
        result.message = "Worker GetTask RPC 失败: " + controller.ErrorText();
        result.failureReason = WorkerCallFailureReason::kTransportFailure;
        return result;
    }
    result.code = response.status().code();
    result.message = response.status().message();
    result.failureReason = MapWorkerCallFailureReason(response.failure_reason(), response.status().code());
    if (result.code != dcp::v1::OPERATION_CODE_OK || response.job_id() != command.jobId ||
        response.state() == dcp::v1::JOB_STATE_UNSPECIFIED || response.progress_percent() > 100) {
        return result;
    }

    result.fetched = true;
    result.state = response.state();
    result.progressPercent = response.progress_percent();
    result.result.CopyFrom(response.result());
    result.errorMessage = response.error_message();
    return result;
}

}  // namespace dcp
