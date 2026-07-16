#include "MasterHttpGateway.h"

#include <cstdint>
#include <limits>
#include <string>

#include <brpc/closure_guard.h>
#include <brpc/controller.h>
#include <brpc/http_status_code.h>
#include <brpc/json2pb/json_to_pb.h>
#include <google/protobuf/message.h>
#include <google/protobuf/util/json_util.h>
#include <nlohmann/json.hpp>

#include "Job/JobManager.h"
#include "Job/JobModel.h"
#include "Log/Log.h"

namespace dcp {
namespace {

struct JobRouteTarget
{
    int catalogId = -1;
    std::string pluginId;
};

JobRouteTarget GetJobRouteTarget(const dcp::v1::JobRequest& request)
{
    switch (request.route_target_case()) {
        case dcp::v1::JobRequest::kId:
            return {request.id(), ""};
        case dcp::v1::JobRequest::kPluginId:
            return {-1, request.plugin_id()};
        case dcp::v1::JobRequest::ROUTE_TARGET_NOT_SET:
            return {};
    }
    return {};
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

void SetHttpStatus(brpc::Controller* controller, int code)
{
    if (controller != nullptr && controller->has_http_request()) {
        controller->http_response().set_status_code(ErrorCodeToHttpStatus(code));
    }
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

/**
 * @brief 解析新路由的原始插件载荷请求
 * @param controller brpc 控制器，URL wildcard 提供 plugin_id
 * @param request 解析后的作业请求
 * @param errorMessage 可选错误信息输出
 * @return 请求合法时返回 true
 */
bool ParseRawPayloadRequest(brpc::Controller* controller, dcp::v1::JobRequest* request, std::string* errorMessage)
{
    const std::string& pluginId = controller->http_request().unresolved_path();
    if (pluginId.empty() || pluginId.find('/') != std::string::npos) {
        SetParseError(errorMessage, "URL 中的 plugin_id 无效");
        return false;
    }

    const std::string rawBody = controller->request_attachment().to_string();
    try {
        const nlohmann::json payload = nlohmann::json::parse(rawBody);
        if (!payload.is_object()) {
            SetParseError(errorMessage, "HTTP 请求体必须是 JSON object");
            return false;
        }
    } catch (const nlohmann::json::exception& exception) {
        WARNLOG("HTTP 插件载荷解析失败：%s", exception.what());
        SetParseError(errorMessage, "HTTP 插件载荷不是有效 JSON");
        return false;
    }

    request->set_plugin_id(pluginId);
    request->set_input_payload(rawBody);
    return true;
}

/**
 * @brief 解析旧 envelope 中的插件路由目标
 * @param envelope 旧版 HTTP envelope
 * @param request 解析后的作业请求
 * @param errorMessage 可选错误信息输出
 * @return 路由字段合法时返回 true
 */
bool ParseLegacyRouteTarget(const nlohmann::json& envelope, dcp::v1::JobRequest* request, std::string* errorMessage)
{
    const auto idIterator = envelope.find("id");
    const auto pluginIdIterator = envelope.find("plugin_id");
    if (idIterator != envelope.end() && pluginIdIterator != envelope.end()) {
        SetParseError(errorMessage, "id 和 plugin_id 不能同时提供");
        return false;
    }

    if (idIterator != envelope.end()) {
        if (!idIterator->is_number_integer()) {
            SetParseError(errorMessage, "id 必须是 int32 整数");
            return false;
        }
        try {
            const std::int64_t catalogId = idIterator->get<std::int64_t>();
            if (catalogId < std::numeric_limits<std::int32_t>::min() ||
                catalogId > std::numeric_limits<std::int32_t>::max()) {
                SetParseError(errorMessage, "id 超出 int32 范围");
                return false;
            }
            request->set_id(static_cast<std::int32_t>(catalogId));
        } catch (const nlohmann::json::exception&) {
            SetParseError(errorMessage, "id 超出 int32 范围");
            return false;
        }
    } else if (pluginIdIterator != envelope.end()) {
        if (!pluginIdIterator->is_string()) {
            SetParseError(errorMessage, "plugin_id 必须是字符串");
            return false;
        }
        request->set_plugin_id(pluginIdIterator->get<std::string>());
    }

    return true;
}

/**
 * @brief 解析旧路由的作业 envelope
 * @param controller brpc 控制器
 * @param request 解析后的作业请求
 * @param errorMessage 可选错误信息输出
 * @return envelope 与 input_payload 合法时返回 true
 */
bool ParseLegacyJobEnvelope(brpc::Controller* controller, dcp::v1::JobRequest* request, std::string* errorMessage)
{
    const std::string rawBody = controller->request_attachment().to_string();
    try {
        const nlohmann::json envelope = nlohmann::json::parse(rawBody);
        if (!envelope.is_object()) {
            SetParseError(errorMessage, "HTTP 请求体必须是 JSON object");
            return false;
        }

        const auto payloadIterator = envelope.find("input_payload");
        if (payloadIterator == envelope.end() || !payloadIterator->is_object()) {
            SetParseError(errorMessage, "input_payload 必须是 JSON object");
            return false;
        }
        if (!ParseLegacyRouteTarget(envelope, request, errorMessage)) {
            return false;
        }

        request->set_input_payload(payloadIterator->dump());
        return true;
    } catch (const nlohmann::json::exception& exception) {
        WARNLOG("旧版 HTTP 作业 envelope 解析失败：%s", exception.what());
        SetParseError(errorMessage, "HTTP 请求体不是有效 JSON");
        return false;
    }
}

/**
 * @brief 根据 HTTP 路由选择原始载荷或旧 envelope 解析方式
 * @param controller brpc 控制器
 * @param request 解析后的作业请求
 * @param errorMessage 可选错误信息输出
 * @return 请求合法时返回 true
 */
bool ParseHttpJobRequest(brpc::Controller* controller, dcp::v1::JobRequest* request, std::string* errorMessage)
{
    if (!controller->http_request().unresolved_path().empty()) {
        return ParseRawPayloadRequest(controller, request, errorMessage);
    }
    return ParseLegacyJobEnvelope(controller, request, errorMessage);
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

MasterHttpGateway::MasterHttpGateway(JobManager& jobManager) : m_jobManager(jobManager) {}

void MasterHttpGateway::SubmitJob(google::protobuf::RpcController* controller, const dcp::v1::JobRequest* request,
                                  dcp::v1::JobResponse* response, google::protobuf::Closure* done)
{
    brpc::ClosureGuard doneGuard(done);
    auto* brpcController = static_cast<brpc::Controller*>(controller);
    const bool isHttp = brpcController != nullptr && brpcController->has_http_request();
    dcp::v1::JobRequest parsedRequest;
    std::string parseError;
    const bool isParsed = !isHttp || ParseHttpJobRequest(brpcController, &parsedRequest, &parseError);
    if (!isParsed) {
        WARNLOG("HTTP 作业请求解析失败：%s", parseError.c_str());
        WriteError(response, brpcController, ErrorCode::kInvalidArgument, parseError);
        return;
    }

    const auto& effectiveRequest = isHttp ? parsedRequest : *request;
    const JobRouteTarget routeTarget = GetJobRouteTarget(effectiveRequest);
    m_jobManager.SubmitJob(routeTarget.catalogId, routeTarget.pluginId, effectiveRequest.input_payload(), response);
    if (response->code() != 0) {
        SetHttpStatus(brpcController, response->code());
    }
    WriteHttpProtoJsonResponse(brpcController, *response);
}

void MasterHttpGateway::Calculate(google::protobuf::RpcController* controller, const dcp::v1::JobRequest* request,
                                  dcp::v1::JobResponse* response, google::protobuf::Closure* done)
{
    brpc::ClosureGuard doneGuard(done);
    auto* brpcController = static_cast<brpc::Controller*>(controller);
    const bool isHttp = brpcController != nullptr && brpcController->has_http_request();
    dcp::v1::JobRequest parsedRequest;
    std::string parseError;
    const bool isParsed = !isHttp || ParseHttpJobRequest(brpcController, &parsedRequest, &parseError);
    if (!isParsed) {
        WARNLOG("HTTP 作业请求解析失败：%s", parseError.c_str());
        WriteError(response, brpcController, ErrorCode::kInvalidArgument, parseError);
        return;
    }

    const auto& effectiveRequest = isHttp ? parsedRequest : *request;
    const JobRouteTarget routeTarget = GetJobRouteTarget(effectiveRequest);
    m_jobManager.Calculate(routeTarget.catalogId, routeTarget.pluginId, effectiveRequest.input_payload(), response);
    if (response->code() != 0) {
        SetHttpStatus(brpcController, response->code());
    }
    WriteHttpProtoJsonResponse(brpcController, *response);
}

void MasterHttpGateway::QueryJob(google::protobuf::RpcController* controller, const dcp::v1::QueryJobRequest* request,
                                 dcp::v1::QueryJobResponse* response, google::protobuf::Closure* done)
{
    brpc::ClosureGuard doneGuard(done);
    auto* brpcController = static_cast<brpc::Controller*>(controller);
    const bool isHttp = brpcController != nullptr && brpcController->has_http_request();
    dcp::v1::QueryJobRequest parsedRequest;
    if (isHttp && !ParseProtoHttpRequestBody(brpcController, &parsedRequest)) {
        WriteError(response, brpcController, ErrorCode::kInvalidArgument, "HTTP 请求体不是有效 JSON");
        return;
    }

    const auto& effectiveRequest = isHttp ? parsedRequest : *request;
    std::string jobId = effectiveRequest.job_id();
    if (jobId.empty() && isHttp) {
        const std::string* queryJobId = brpcController->http_request().uri().GetQuery("job_id");
        if (queryJobId != nullptr) {
            jobId = *queryJobId;
        }
    }
    m_jobManager.QueryJob(jobId, response);
    if (response->code() != 0) {
        SetHttpStatus(brpcController, response->code());
    }
    WriteHttpProtoJsonResponse(brpcController, *response);
}

void MasterHttpGateway::ListAlgorithms(google::protobuf::RpcController* controller,
                                       const dcp::v1::ListAlgorithmsRequest* request,
                                       dcp::v1::ListAlgorithmsResponse* response, google::protobuf::Closure* done)
{
    (void)controller;
    (void)request;
    brpc::ClosureGuard doneGuard(done);
    m_jobManager.ListAlgorithms(response);
}

void MasterHttpGateway::ListModels(google::protobuf::RpcController* controller,
                                   const dcp::v1::ListModelsRequest* request, dcp::v1::ListModelsResponse* response,
                                   google::protobuf::Closure* done)
{
    (void)controller;
    (void)request;
    brpc::ClosureGuard doneGuard(done);
    m_jobManager.ListModels(response);
}

}  // namespace dcp
