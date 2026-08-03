/**
 * @file WorkerTaskClient.cpp
 * @brief Master→Worker 具体 RPC 客户端实现
 */

#include "WorkerTaskClient.h"

#include <memory>
#include <mutex>

#include <brpc/controller.h>
#include <google/protobuf/util/json_util.h>

#include "Log/Log.h"
#include "worker_execution.pb.h"

namespace dcp {
namespace {

/** @brief 将 Proto 业务响应映射为内部 WorkerCallStatus */
WorkerCallStatus MapProtoToCallStatus(dcp::v1::OperationCode code, dcp::v1::WorkerFailureReason reason)
{
    if (code == dcp::v1::OPERATION_CODE_OK) {
        return WorkerCallStatus::kOk;
    }
    switch (code) {
        case dcp::v1::OPERATION_CODE_NOT_FOUND:
            return WorkerCallStatus::kNotFound;
        case dcp::v1::OPERATION_CODE_INVALID_ARGUMENT:
            return WorkerCallStatus::kInvalidArgument;
        case dcp::v1::OPERATION_CODE_ALREADY_EXISTS:
            return WorkerCallStatus::kAlreadyExists;
        case dcp::v1::OPERATION_CODE_UNAVAILABLE:
            switch (reason) {
                case dcp::v1::WORKER_FAILURE_REASON_INSTANCE_MISMATCH:
                    return WorkerCallStatus::kInstanceMismatch;
                case dcp::v1::WORKER_FAILURE_REASON_CAPACITY_EXHAUSTED:
                    return WorkerCallStatus::kCapacityExhausted;
                case dcp::v1::WORKER_FAILURE_REASON_REJECTED:
                    return WorkerCallStatus::kRejected;
                case dcp::v1::WORKER_FAILURE_REASON_INTERNAL:
                    return WorkerCallStatus::kInternal;
                case dcp::v1::WORKER_FAILURE_REASON_UNSPECIFIED:
                default:
                    return WorkerCallStatus::kUnavailable;
            }
        case dcp::v1::OPERATION_CODE_TIMEOUT:
            return WorkerCallStatus::kUnavailable;
        case dcp::v1::OPERATION_CODE_NOT_SUPPORTED:
            return WorkerCallStatus::kInvalidArgument;
        case dcp::v1::OPERATION_CODE_INTERNAL_ERROR:
            return WorkerCallStatus::kInternal;
        case dcp::v1::OPERATION_CODE_UNSPECIFIED:
        default:
            return WorkerCallStatus::kInternal;
    }
}

/** @brief 将 Proto JobState 转换为内部 JobState */
JobState ProtoJobStateToInternal(dcp::v1::JobState state)
{
    switch (state) {
        case dcp::v1::JOB_STATE_PENDING:
            return JobState::kPending;
        case dcp::v1::JOB_STATE_RUNNING:
            return JobState::kRunning;
        case dcp::v1::JOB_STATE_SUCCEEDED:
            return JobState::kSucceeded;
        case dcp::v1::JOB_STATE_FAILED:
            return JobState::kFailed;
        default:
            return JobState::kPending;
    }
}

/** @brief 将 protobuf Struct 序列化为 JSON；失败时不得伪装成成功结果 */
bool StructToJson(const google::protobuf::Struct& protoStruct, std::string* json)
{
    if (json == nullptr) {
        return false;
    }
    json->clear();
    if (protoStruct.fields().empty()) {
        return true;
    }
    google::protobuf::util::JsonPrintOptions options;
    options.preserve_proto_field_names = true;
    return google::protobuf::util::MessageToJsonString(protoStruct, json, options).ok();
}

}  // namespace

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

StartTaskResult WorkerTaskClient::StartTask(const WorkerDispatchTarget& target, const StartTaskCommand& command)
{
    brpc::Channel* channel = GetChannel(target.endpoint);
    if (channel == nullptr) {
        return {WorkerCallStatus::kTransportFailure, "无法连接选定的 Worker"};
    }

    dcp::v1::WorkerExecutionService_Stub stub(channel);
    brpc::Controller controller;
    controller.set_max_retry(0);
    dcp::v1::StartTaskRequest request;
    request.set_job_id(command.jobId);
    request.set_route_key(command.routeKey);
    request.set_payload_json(command.payloadJson);
    request.set_expected_worker_instance_id(target.workerInstanceId);
    dcp::v1::StartTaskResponse response;
    stub.StartTask(&controller, &request, &response, nullptr);
    if (controller.Failed()) {
        return {WorkerCallStatus::kIndeterminate, "Worker StartTask RPC 传输未知: " + controller.ErrorText()};
    }
    return {MapProtoToCallStatus(response.status().code(), response.failure_reason()), response.status().message()};
}

CalculateResult WorkerTaskClient::CalculateTask(const WorkerDispatchTarget& target, const CalculateCommand& command)
{
    brpc::Channel* channel = GetChannel(target.endpoint);
    if (channel == nullptr) {
        return {WorkerCallStatus::kTransportFailure, {}, "无法连接选定的 Worker"};
    }

    dcp::v1::WorkerExecutionService_Stub stub(channel);
    brpc::Controller controller;
    dcp::v1::CalculateTaskRequest request;
    request.set_route_key(command.routeKey);
    request.set_payload_json(command.payloadJson);
    request.set_expected_worker_instance_id(target.workerInstanceId);
    dcp::v1::CalculateTaskResponse response;
    stub.CalculateTask(&controller, &request, &response, nullptr);
    if (controller.Failed()) {
        return {WorkerCallStatus::kTransportFailure, {}, "Worker CalculateTask RPC 失败: " + controller.ErrorText()};
    }

    CalculateResult result;
    result.status = MapProtoToCallStatus(response.status().code(), response.failure_reason());
    result.message = response.status().message();
    if (result.status == WorkerCallStatus::kOk && !StructToJson(response.result(), &result.resultJson)) {
        result.status = WorkerCallStatus::kInternal;
        result.resultJson.clear();
        result.message = "Worker CalculateTask 结果 JSON 序列化失败";
    }
    return result;
}

QueryTaskResult WorkerTaskClient::GetTask(const WorkerDispatchTarget& target, const QueryTaskCommand& command)
{
    brpc::Channel* channel = GetChannel(target.endpoint);
    if (channel == nullptr) {
        return {WorkerCallStatus::kTransportFailure, false, JobState::kPending, 0, {}, {}, "无法连接选定的 Worker"};
    }

    dcp::v1::WorkerExecutionService_Stub stub(channel);
    brpc::Controller controller;
    controller.set_timeout_ms(m_options.getTaskTimeoutMs);
    dcp::v1::GetTaskRequest request;
    request.set_job_id(command.jobId);
    request.set_expected_worker_instance_id(target.workerInstanceId);
    dcp::v1::GetTaskResponse response;
    stub.GetTask(&controller, &request, &response, nullptr);
    if (controller.Failed()) {
        return {WorkerCallStatus::kTransportFailure,
                false,
                JobState::kPending,
                0,
                {},
                {},
                "Worker GetTask RPC 失败: " + controller.ErrorText()};
    }

    QueryTaskResult result;
    result.status = MapProtoToCallStatus(response.status().code(), response.failure_reason());
    result.message = response.status().message();
    const auto protoState = response.state();
    if (result.status != WorkerCallStatus::kOk || response.job_id() != command.jobId ||
        !dcp::v1::JobState_IsValid(static_cast<int>(protoState)) || protoState == dcp::v1::JOB_STATE_UNSPECIFIED ||
        response.progress_percent() > 100) {
        return result;
    }

    if (!StructToJson(response.result(), &result.resultJson)) {
        result.status = WorkerCallStatus::kInternal;
        result.message = "Worker GetTask 结果 JSON 序列化失败";
        return result;
    }

    result.fetched = true;
    result.state = ProtoJobStateToInternal(protoState);
    result.progressPercent = response.progress_percent();
    result.errorMessage = response.error_message();
    return result;
}

}  // namespace dcp
