/**
 * @file HttpGateway.cpp
 * @brief Master 北向 HTTP/RPC 网关实现
 */

#include "HttpGateway.h"

#include <cstdint>
#include <string>

#include <brpc/closure_guard.h>
#include <brpc/controller.h>
#include <brpc/http_status_code.h>
#include <brpc/json2pb/json_to_pb.h>
#include <google/protobuf/message.h>
#include <google/protobuf/util/json_util.h>
#include <nlohmann/json.hpp>

#include "Job/JobService.h"
#include "Log/Log.h"
#include "Protocol/ProtocolValidation.h"
#include "Worker/WorkerService.h"
#include "Worker/WorkerTaskClient.h"

namespace dcp {
namespace {

enum class ErrorCode
{
    kOk = 0,
    kInvalidArgument = 1001,
    kNotFound = 1002,
    kConflict = 1003,
    kInternal = 2001,
    kUnavailable = 2002,
    kTimeout = 2003,
};

constexpr std::string_view kPluginPathPrefix = "/api/dcp/v1/plugins/";
constexpr std::string_view kNewCalculateSuffix = "/calculate";
constexpr std::string_view kNewJobSuffix = "/jobs";
constexpr std::string_view kJobPathPrefix = "/api/dcp/v1/jobs/";
constexpr std::string_view kLegacyCalculatePath = "/api/dcp/v1/jobs/calculate";

bool HasPrefixAndSuffix(std::string_view value, std::string_view prefix, std::string_view suffix)
{
    return value.size() > prefix.size() + suffix.size() && value.substr(0, prefix.size()) == prefix &&
           value.substr(value.size() - suffix.size()) == suffix;
}

std::string ExtractPathValue(std::string_view path, std::string_view prefix, std::string_view suffix)
{
    return std::string(path.substr(prefix.size(), path.size() - prefix.size() - suffix.size()));
}

bool IsNewCalculatePath(std::string_view path)
{
    return HasPrefixAndSuffix(path, kPluginPathPrefix, kNewCalculateSuffix);
}

bool IsNewSubmitPath(std::string_view path)
{
    return HasPrefixAndSuffix(path, kPluginPathPrefix, kNewJobSuffix);
}

bool IsNewQueryPath(std::string_view path)
{
    if (path.substr(0, std::min(path.size(), kJobPathPrefix.size())) != kJobPathPrefix ||
        path.size() <= kJobPathPrefix.size()) {
        return false;
    }
    const std::string_view jobId = path.substr(kJobPathPrefix.size());
    return jobId != "calculate" && jobId != "submit" && jobId != "status" && jobId.find('/') == std::string::npos;
}

int ErrorCodeToHttpStatus(int code)
{
    switch (static_cast<ErrorCode>(code)) {
        case ErrorCode::kOk:
            return brpc::HTTP_STATUS_OK;
        case ErrorCode::kInvalidArgument:
            return brpc::HTTP_STATUS_BAD_REQUEST;
        case ErrorCode::kNotFound:
            return brpc::HTTP_STATUS_NOT_FOUND;
        case ErrorCode::kConflict:
            return brpc::HTTP_STATUS_CONFLICT;
        case ErrorCode::kUnavailable:
            return brpc::HTTP_STATUS_SERVICE_UNAVAILABLE;
        case ErrorCode::kTimeout:
            return brpc::HTTP_STATUS_GATEWAY_TIMEOUT;
        case ErrorCode::kInternal:
        default:
            return brpc::HTTP_STATUS_INTERNAL_SERVER_ERROR;
    }
}

ErrorCode JobEventCodeToErrorCode(JobEventCode code)
{
    switch (code) {
        case JobEventCode::kOk:
            return ErrorCode::kOk;
        case JobEventCode::kInvalidArgument:
            return ErrorCode::kInvalidArgument;
        case JobEventCode::kNotFound:
            return ErrorCode::kNotFound;
        case JobEventCode::kAlreadyExists:
            return ErrorCode::kConflict;
        case JobEventCode::kUnavailable:
            return ErrorCode::kUnavailable;
        case JobEventCode::kInternalError:
        default:
            return ErrorCode::kInternal;
    }
}

ErrorCode OperationCodeToErrorCode(dcp::v1::OperationCode code)
{
    switch (code) {
        case dcp::v1::OPERATION_CODE_OK:
            return ErrorCode::kOk;
        case dcp::v1::OPERATION_CODE_INVALID_ARGUMENT:
            return ErrorCode::kInvalidArgument;
        case dcp::v1::OPERATION_CODE_NOT_FOUND:
            return ErrorCode::kNotFound;
        case dcp::v1::OPERATION_CODE_ALREADY_EXISTS:
            return ErrorCode::kConflict;
        case dcp::v1::OPERATION_CODE_UNAVAILABLE:
            return ErrorCode::kUnavailable;
        case dcp::v1::OPERATION_CODE_TIMEOUT:
            return ErrorCode::kTimeout;
        case dcp::v1::OPERATION_CODE_NOT_SUPPORTED:
        case dcp::v1::OPERATION_CODE_INTERNAL_ERROR:
        case dcp::v1::OPERATION_CODE_UNSPECIFIED:
        default:
            return ErrorCode::kInternal;
    }
}

void SetHttpStatus(brpc::Controller* controller, int code)
{
    if (controller != nullptr && controller->has_http_request()) {
        controller->http_response().set_status_code(ErrorCodeToHttpStatus(code));
    }
}

template <typename TResponse>
void WriteOperationStatus(TResponse* response, brpc::Controller* controller, dcp::v1::OperationCode code,
                          const std::string& message)
{
    const ErrorCode errorCode = OperationCodeToErrorCode(code);
    response->set_code(static_cast<int>(errorCode));
    response->set_message(message);
    SetHttpStatus(controller, response->code());
}

template <typename TResponse>
void WriteJobEventStatus(TResponse* response, brpc::Controller* controller, JobEventCode code,
                         const std::string& message)
{
    const ErrorCode errorCode = JobEventCodeToErrorCode(code);
    response->set_code(static_cast<int>(errorCode));
    response->set_message(message);
    SetHttpStatus(controller, response->code());
}

template <typename TResponse>
bool RequireHttpMethod(brpc::Controller* controller, brpc::HttpMethod expected, TResponse* response)
{
    if (controller == nullptr || !controller->has_http_request() || controller->http_request().method() == expected) {
        return true;
    }
    response->set_code(static_cast<int>(ErrorCode::kInvalidArgument));
    response->set_message("HTTP method 不受支持");
    controller->http_response().set_status_code(brpc::HTTP_STATUS_METHOD_NOT_ALLOWED);
    return false;
}

template <typename TResponse>
void WriteError(TResponse* response, brpc::Controller* controller, ErrorCode code, const std::string& message)
{
    response->set_code(static_cast<int>(code));
    response->set_message(message);
    SetHttpStatus(controller, response->code());
}

/**
 * @brief 设置 HTTP 请求解析错误
 * @param errorMessage 可选错误信息输出
 * @param message 中文错误信息
 */
void SetParseError(std::string* errorMessage, const std::string& message)
{
    if (errorMessage != nullptr) {
        *errorMessage = message;
    }
}

/**
 * @brief 使用 json2pb 解析不含插件载荷的普通 HTTP 请求体
 * @param controller brpc 控制器
 * @param request 解析后的 protobuf 请求
 * @return 解析成功或请求不需要解析时返回 true
 */
template <typename TRequest>
bool ParseProtoHttpRequestBody(brpc::Controller* controller, TRequest* request)
{
    if (controller == nullptr || !controller->has_http_request()) {
        return true;
    }

    const std::string rawBody = controller->request_attachment().to_string();
    if (rawBody.empty()) {
        return true;
    }

    std::string parseError;
    if (!json2pb::JsonToProtoMessage(rawBody, request, &parseError)) {
        WARNLOG("HTTP 请求体解析失败：%s", parseError.c_str());
        return false;
    }
    return true;
}

bool ParseJsonObjectBody(brpc::Controller* controller, std::string* payloadJson, std::string* errorMessage)
{
    const std::string rawBody = controller->request_attachment().to_string();
    const nlohmann::json payload = nlohmann::json::parse(rawBody, nullptr, false);
    if (payload.is_discarded()) {
        SetParseError(errorMessage, "HTTP 请求体不是有效 JSON");
        return false;
    }
    if (!payload.is_object()) {
        SetParseError(errorMessage, "HTTP 请求体必须是 JSON object");
        return false;
    }
    *payloadJson = rawBody;
    return true;
}

bool ParseNewRouteRequest(brpc::Controller* controller, std::string_view suffix, std::string* routeKey,
                          std::string* payloadJson, std::string* errorMessage)
{
    const std::string& path = controller->http_request().uri().path();
    if (path.find("//") != std::string::npos || !HasPrefixAndSuffix(path, kPluginPathPrefix, suffix)) {
        SetParseError(errorMessage, "HTTP route 路径无效");
        return false;
    }
    *routeKey = ExtractPathValue(path, kPluginPathPrefix, suffix);
    if (!IsValidRouteKey(*routeKey)) {
        SetParseError(errorMessage, "URL 中的 route_key 无效");
        return false;
    }
    return ParseJsonObjectBody(controller, payloadJson, errorMessage);
}

/** @brief 旧同步 HTTP 请求的边界转换结果 */
struct LegacyCalculateResolution
{
    bool ok = false;
    std::string routeKey;
    std::string payloadJson;
    ErrorCode errorCode = ErrorCode::kInvalidArgument;
    std::string errorMessage;
};

/**
 * @brief 将旧同步 HTTP 请求转换为 route_key 与插件载荷
 * @param controller brpc 控制器
 * @param workerService Worker 状态权威（提供模型索引）
 * @return 转换结果，成功时包含 route_key 和解包后的插件载荷
 */
LegacyCalculateResolution ParseLegacyCalculateRequest(brpc::Controller* controller,
                                                      const WorkerService& workerService)
{
    LegacyCalculateResolution resolution;
    const std::string rawBody = controller->request_attachment().to_string();
    const nlohmann::json envelope = nlohmann::json::parse(rawBody, nullptr, false);
    if (envelope.is_discarded()) {
        resolution.errorMessage = "HTTP 请求体不是有效 JSON";
        return resolution;
    }
    if (!envelope.is_object()) {
        resolution.errorMessage = "HTTP 请求体必须是 JSON object";
        return resolution;
    }

    const auto idIterator = envelope.find("id");
    if (idIterator == envelope.end()) {
        resolution.errorMessage = "旧 HTTP 请求缺少 id";
        return resolution;
    }
    if (!idIterator->is_number_integer()) {
        resolution.errorMessage = "旧 HTTP 请求的 id 必须是正整数";
        return resolution;
    }

    const auto inputPayloadIterator = envelope.find("input_payload");
    if (inputPayloadIterator == envelope.end() || !inputPayloadIterator->is_object()) {
        resolution.errorMessage = "旧 HTTP 请求的 input_payload 必须是 JSON object";
        return resolution;
    }

    std::int64_t pluginId = -1;
    try {
        pluginId = idIterator->get<std::int64_t>();
    } catch (const nlohmann::json::exception&) {
        resolution.errorMessage = "旧 HTTP 请求的 id 超出 int64 范围";
        return resolution;
    }
    if (pluginId <= 0) {
        resolution.errorMessage = "旧 HTTP 请求的 id 必须是正整数";
        return resolution;
    }

    const ModelLookupResult lookup = workerService.ResolveModel(pluginId);
    if (lookup.status == ModelLookupStatus::kNotFound) {
        resolution.errorCode = ErrorCode::kNotFound;
        resolution.errorMessage = "id 对应的 plugin_id 当前不可用";
        return resolution;
    }
    if (lookup.status == ModelLookupStatus::kConflict) {
        resolution.errorCode = ErrorCode::kConflict;
        resolution.errorMessage = "plugin_id 对应多个 route_key";
        return resolution;
    }

    resolution.ok = true;
    resolution.routeKey = lookup.routeKey;
    resolution.payloadJson = inputPayloadIterator->dump();
    return resolution;
}

const char* InternalJobStateToString(JobState state)
{
    switch (state) {
        case JobState::kPending:
            return "PENDING";
        case JobState::kRunning:
            return "RUNNING";
        case JobState::kSucceeded:
            return "SUCCESS";
        case JobState::kFailed:
            return "FAILED";
        default:
            return "UNKNOWN";
    }
}

/**
 * @brief 按 protobuf 标准 JSON 映射写入 HTTP 响应
 * @param controller brpc Controller；非 HTTP 请求时不处理
 * @param response 完整 protobuf 响应，不检查或解释任何业务字段
 *
 * 序列化失败时写入通用 HTTP 500 响应，不将插件或业务字段知识引入 Master。
 */
void WriteHttpProtoJsonResponse(brpc::Controller* controller, const google::protobuf::Message& response)
{
    if (controller == nullptr || !controller->has_http_request()) {
        return;
    }

    google::protobuf::util::JsonPrintOptions options;
    options.preserve_proto_field_names = true;

    std::string responseJson;
    const auto serializeStatus = google::protobuf::util::MessageToJsonString(response, &responseJson, options);
    if (!serializeStatus.ok()) {
        controller->http_response().set_status_code(brpc::HTTP_STATUS_INTERNAL_SERVER_ERROR);
        controller->http_response().set_content_type("application/json");
        controller->response_attachment().clear();
        const std::string errorJson = "{\"code\":" + std::to_string(static_cast<int>(ErrorCode::kInternal)) +
                                      ",\"message\":\"HTTP 响应序列化失败\"}";
        controller->response_attachment().append(errorJson);
        return;
    }

    controller->response_attachment().append(responseJson);
    controller->http_response().set_content_type("application/json");
}

}  // namespace

HttpGateway::HttpGateway(WorkerService& workerService, WorkerTaskClient& taskClient, JobService& jobService)
    : m_workerService(workerService), m_taskClient(taskClient), m_jobService(jobService)
{
}

void HttpGateway::SubmitJob(google::protobuf::RpcController* controller, const dcp::v1::JobRequest* request,
                                  dcp::v1::JobResponse* response, google::protobuf::Closure* done)
{
    brpc::ClosureGuard doneGuard(done);
    auto* brpcController = static_cast<brpc::Controller*>(controller);
    const bool isHttp = brpcController != nullptr && brpcController->has_http_request();
    if (isHttp && !RequireHttpMethod(brpcController, brpc::HTTP_METHOD_POST, response)) {
        WriteHttpProtoJsonResponse(brpcController, *response);
        return;
    }

    std::string routeKey;
    std::string payloadJson;
    if (isHttp && IsNewSubmitPath(brpcController->http_request().uri().path())) {
        std::string parseError;
        if (!ParseNewRouteRequest(brpcController, kNewJobSuffix, &routeKey, &payloadJson, &parseError)) {
            WriteError(response, brpcController, ErrorCode::kInvalidArgument, parseError);
            WriteHttpProtoJsonResponse(brpcController, *response);
            return;
        }
    } else {
        routeKey = request->route_key();
        payloadJson = request->input_payload();
        if (!IsValidRouteKey(routeKey)) {
            WriteError(response, brpcController, ErrorCode::kInvalidArgument, "route_key 无效");
            WriteHttpProtoJsonResponse(brpcController, *response);
            return;
        }
    }

    const RouteJobStartResult result = m_jobService.StartJob(routeKey, payloadJson);
    WriteJobEventStatus(response, brpcController, result.code, result.message);
    response->set_job_id(result.jobId);
    response->set_status(result.code == JobEventCode::kOk ? "PENDING" : "FAILED");
    WriteHttpProtoJsonResponse(brpcController, *response);
}

void HttpGateway::Calculate(google::protobuf::RpcController* controller, const dcp::v1::JobRequest* request,
                                  dcp::v1::JobResponse* response, google::protobuf::Closure* done)
{
    brpc::ClosureGuard doneGuard(done);
    auto* brpcController = static_cast<brpc::Controller*>(controller);
    const bool isHttp = brpcController != nullptr && brpcController->has_http_request();
    if (isHttp && !RequireHttpMethod(brpcController, brpc::HTTP_METHOD_POST, response)) {
        WriteHttpProtoJsonResponse(brpcController, *response);
        return;
    }

    std::string routeKey;
    std::string payloadJson;
    const std::string path = isHttp ? brpcController->http_request().uri().path() : "";
    if (isHttp && IsNewCalculatePath(path)) {
        std::string parseError;
        if (!ParseNewRouteRequest(brpcController, kNewCalculateSuffix, &routeKey, &payloadJson, &parseError)) {
            WriteError(response, brpcController, ErrorCode::kInvalidArgument, parseError);
            WriteHttpProtoJsonResponse(brpcController, *response);
            return;
        }
    } else if (isHttp && path == kLegacyCalculatePath) {
        const LegacyCalculateResolution resolution = ParseLegacyCalculateRequest(brpcController, m_workerService);
        if (!resolution.ok) {
            WriteError(response, brpcController, resolution.errorCode, resolution.errorMessage);
            WriteHttpProtoJsonResponse(brpcController, *response);
            return;
        }
        routeKey = resolution.routeKey;
        payloadJson = resolution.payloadJson;
    } else {
        routeKey = request->route_key();
        payloadJson = request->input_payload();
        if (!IsValidRouteKey(routeKey)) {
            WriteError(response, brpcController, ErrorCode::kInvalidArgument, "route_key 无效");
            WriteHttpProtoJsonResponse(brpcController, *response);
            return;
        }
    }

    // 选择 Worker 并执行同步计算
    const nlohmann::json payload = nlohmann::json::parse(payloadJson, nullptr, false);
    if (!IsValidRouteKey(routeKey) || payload.is_discarded() || !payload.is_object()) {
        WriteOperationStatus(response, brpcController, dcp::v1::OPERATION_CODE_INVALID_ARGUMENT,
                             "route_key 或 JSON payload 无效");
        WriteHttpProtoJsonResponse(brpcController, *response);
        return;
    }

    const WorkerRouteSelectionResult selection = m_workerService.SelectWorker(routeKey);
    if (!selection.target.has_value()) {
        const bool routeNotFound = selection.status == WorkerRouteSelectionStatus::kNotFound;
        WriteOperationStatus(response, brpcController,
                             routeNotFound ? dcp::v1::OPERATION_CODE_NOT_FOUND : dcp::v1::OPERATION_CODE_UNAVAILABLE,
                             routeNotFound ? "route_key 没有可用 Worker" : "支持 route_key 的 Worker 均已满载");
        response->set_status("FAILED");
        WriteHttpProtoJsonResponse(brpcController, *response);
        return;
    }

    RouteCalculationDispatchResult result =
        m_taskClient.CalculateTask(CalculateTaskCommand{*selection.target, routeKey, payloadJson});
    if (result.failureReason == WorkerCallFailureReason::kInstanceMismatch) {
        m_workerService.InvalidateSession(*selection.target, "Worker 实例已变更");
    }
    WriteOperationStatus(response, brpcController, result.code, result.message);
    response->set_status(result.code == dcp::v1::OPERATION_CODE_OK ? "SUCCESS" : "FAILED");
    response->mutable_result()->CopyFrom(result.result);
    WriteHttpProtoJsonResponse(brpcController, *response);
}

void HttpGateway::QueryJob(google::protobuf::RpcController* controller, const dcp::v1::QueryJobRequest* request,
                                 dcp::v1::QueryJobResponse* response, google::protobuf::Closure* done)
{
    brpc::ClosureGuard doneGuard(done);
    auto* brpcController = static_cast<brpc::Controller*>(controller);
    const bool isHttp = brpcController != nullptr && brpcController->has_http_request();
    if (isHttp && !RequireHttpMethod(brpcController, brpc::HTTP_METHOD_GET, response)) {
        WriteHttpProtoJsonResponse(brpcController, *response);
        return;
    }
    dcp::v1::QueryJobRequest parsedRequest;
    if (isHttp && !ParseProtoHttpRequestBody(brpcController, &parsedRequest)) {
        WriteError(response, brpcController, ErrorCode::kInvalidArgument, "HTTP 请求体不是有效 JSON");
        WriteHttpProtoJsonResponse(brpcController, *response);
        return;
    }

    const auto& effectiveRequest = isHttp ? parsedRequest : *request;
    std::string jobId = effectiveRequest.job_id();
    if (isHttp && IsNewQueryPath(brpcController->http_request().uri().path())) {
        jobId = std::string(brpcController->http_request().uri().path().substr(kJobPathPrefix.size()));
    } else if (jobId.empty() && isHttp) {
        const std::string* queryJobId = brpcController->http_request().uri().GetQuery("job_id");
        if (queryJobId != nullptr) {
            jobId = *queryJobId;
        }
    }
    const auto record = m_jobService.GetJob(jobId);
    if (!record.has_value()) {
        WriteOperationStatus(response, brpcController, dcp::v1::OPERATION_CODE_NOT_FOUND, "Job 不存在");
        response->set_found(false);
        WriteHttpProtoJsonResponse(brpcController, *response);
        return;
    }
    WriteOperationStatus(response, brpcController, dcp::v1::OPERATION_CODE_OK, "查询成功");
    response->set_found(true);
    response->set_job_id(record->jobId);
    response->set_status(InternalJobStateToString(record->state));
    response->set_progress(static_cast<double>(record->progressPercent) / 100.0);
    // 将 JSON 字符串结果解析回 protobuf Struct
    if (!record->resultJson.empty()) {
        google::protobuf::util::JsonStringToMessage(record->resultJson, response->mutable_result());
    }
    response->set_error_message(record->errorMessage);
    WriteHttpProtoJsonResponse(brpcController, *response);
}

void HttpGateway::ListAlgorithms(google::protobuf::RpcController* controller,
                                       const dcp::v1::ListAlgorithmsRequest* request,
                                       dcp::v1::ListAlgorithmsResponse* response, google::protobuf::Closure* done)
{
    (void)controller;
    (void)request;
    brpc::ClosureGuard doneGuard(done);
    response->set_code(static_cast<int>(ErrorCode::kOk));
    response->set_message("ok");
    for (const auto& algorithm : m_workerService.ListAlgorithms()) {
        auto* info = response->add_algorithms();
        info->set_name(algorithm.name);
        info->set_worker_count(algorithm.workerCount);
    }
    WriteHttpProtoJsonResponse(static_cast<brpc::Controller*>(controller), *response);
}

void HttpGateway::ListModels(google::protobuf::RpcController* controller,
                                   const dcp::v1::ListModelsRequest* request, dcp::v1::ListModelsResponse* response,
                                   google::protobuf::Closure* done)
{
    (void)controller;
    (void)request;
    brpc::ClosureGuard doneGuard(done);
    response->set_code(static_cast<int>(ErrorCode::kOk));
    response->set_message("ok");
    for (const auto& model : m_workerService.ListModels()) {
        auto* info = response->add_models();
        info->set_plugin_id(model.pluginId);
        info->set_route_key(model.routeKey);
        info->set_model_info(model.modelInfoJson);
    }
    WriteHttpProtoJsonResponse(static_cast<brpc::Controller*>(controller), *response);
}

}  // namespace dcp
