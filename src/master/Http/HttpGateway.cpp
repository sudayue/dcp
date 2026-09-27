/**
 * @file HttpGateway.cpp
 * @brief Master 北向 HTTP 网关实现（cpp-httplib + nlohmann/json）
 */

#include "HttpGateway.h"

#include <algorithm>
#include <cstdint>
#include <future>
#include <httplib.h>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include <nlohmann/json.hpp>

#include "HttpServer.h"
#include "Job/JobService.h"
#include "Log/Log.h"
#include "Json/JsonObjectText.h"
#include "Plugin/PluginIdentity.h"
#include "Protocol/ProtocolValidation.h"
#include "Worker/WorkerService.h"

namespace dcp {
namespace {

/** @brief 北向统一错误码（与原 protobuf 合同的 code 字段一致） */
enum class ErrorCode
{
    kOk = 0,
    kInvalidArgument = 1001,
    kNotFound = 1002,
    kConflict = 1003,
    kInternal = 2001,
    kUnavailable = 2002,
    kTimeout = 2003,
    kExecutionFailed = 2004,
};

constexpr std::string_view kPluginsPath = "/api/dcp/v1/plugins";
constexpr std::string_view kPluginPathPrefix = "/api/dcp/v1/plugins/";
constexpr std::string_view kNewCalculateSuffix = "/calculate";
constexpr std::string_view kNewJobSuffix = "/jobs";
constexpr std::string_view kJobPathPrefix = "/api/dcp/v1/jobs/";
constexpr std::string_view kLegacyCalculatePath = "/api/dcp/v1/jobs/calculate";
constexpr std::string_view kLegacyJobStatusPath = "/api/dcp/v1/jobs/status";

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

bool HasJobsPrefix(std::string_view path)
{
    return path.substr(0, std::min(path.size(), kJobPathPrefix.size())) == kJobPathPrefix;
}

bool IsNewQueryPath(std::string_view path)
{
    if (!HasJobsPrefix(path) || path.size() <= kJobPathPrefix.size()) {
        return false;
    }
    const std::string_view jobId = path.substr(kJobPathPrefix.size());
    return jobId != "calculate" && jobId != "submit" && jobId != "status" && jobId.find('/') == std::string::npos;
}

/** @brief ErrorCode 到 HTTP 状态码的固定映射 */
int ErrorCodeToHttpStatus(ErrorCode code)
{
    switch (code) {
        case ErrorCode::kOk:
            return 200;
        case ErrorCode::kInvalidArgument:
            return 400;
        case ErrorCode::kNotFound:
            return 404;
        case ErrorCode::kConflict:
            return 409;
        case ErrorCode::kUnavailable:
            return 503;
        case ErrorCode::kTimeout:
            return 504;
        case ErrorCode::kExecutionFailed:
        case ErrorCode::kInternal:
        default:
            return 500;
    }
}

/** @brief 将内部执行状态映射为北向错误码 */
ErrorCode MapExecutionCodeToErrorCode(execution_contract::ExecutionCode code)
{
    using execution_contract::ExecutionCode;
    switch (code) {
        case ExecutionCode::kSucceeded:
            return ErrorCode::kOk;
        case ExecutionCode::kNotFound:
            return ErrorCode::kNotFound;
        case ExecutionCode::kInvalidArgument:
            return ErrorCode::kInvalidArgument;
        // 超时单独分支（504）：它与“容量满/不可用”（503）语义不同——前者执行是否
        // 完成未知且不得透明重试，后者可重试。归到 503 会使 ErrorCodeToHttpStatus
        // 中既有的 504 分支成为死码，也使客户端无法区分两者
        case ExecutionCode::kTimeout:
            return ErrorCode::kTimeout;
        case ExecutionCode::kExecutionFailed:
            return ErrorCode::kExecutionFailed;
        case ExecutionCode::kUnavailable:
        case ExecutionCode::kTransportFailure:
        case ExecutionCode::kInstanceMismatch:
            return ErrorCode::kUnavailable;
        case ExecutionCode::kInternal:
        default:
            return ErrorCode::kInternal;
    }
}

/**
 * @brief 执行码到稳定字符串的映射
 *
 * 作为 Job 查询响应的 `job_error_code`，供客户端按机器可读值分支。
 * 字符串一旦发布即为契约，**不得随文案调整而改变**；新增执行码时在末尾追加。
 */
const char* ExecutionCodeToStableString(execution_contract::ExecutionCode code)
{
    using execution_contract::ExecutionCode;
    switch (code) {
        case ExecutionCode::kSucceeded:
            return "SUCCEEDED";
        case ExecutionCode::kInvalidArgument:
            return "INVALID_ARGUMENT";
        case ExecutionCode::kNotFound:
            return "NOT_FOUND";
        case ExecutionCode::kUnavailable:
            return "UNAVAILABLE";
        case ExecutionCode::kExecutionFailed:
            return "EXECUTION_FAILED";
        case ExecutionCode::kTimeout:
            return "TIMEOUT";
        case ExecutionCode::kTransportFailure:
            return "TRANSPORT_FAILURE";
        case ExecutionCode::kInstanceMismatch:
            return "INSTANCE_MISMATCH";
        case ExecutionCode::kInternal:
        default:
            return "INTERNAL";
    }
}

ErrorCode JobStartCodeToErrorCode(JobStartCode code)
{
    switch (code) {
        case JobStartCode::kOk:
            return ErrorCode::kOk;
        case JobStartCode::kInvalidArgument:
            return ErrorCode::kInvalidArgument;
        case JobStartCode::kUnavailable:
            return ErrorCode::kUnavailable;
        case JobStartCode::kInternalError:
        default:
            return ErrorCode::kInternal;
    }
}

/** @brief 内部 PluginType 映射为 /plugins 外部枚举名（沿用 protobuf JSON 枚举名合同） */
std::string_view PluginTypeJsonName(PluginType type) noexcept
{
    switch (type) {
        case PluginType::kModel:
            return "MODEL";
        case PluginType::kHost:
            return "HOST";
    }
    return "UNSPECIFIED";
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

GatewayHttpResponse MakeResponse(ErrorCode code, nlohmann::json body)
{
    GatewayHttpResponse response;
    response.status = ErrorCodeToHttpStatus(code);
    // 复刻 protobuf JSON：code 为默认值 0 时省略
    if (code != ErrorCode::kOk) {
        body["code"] = static_cast<int>(code);
    }
    response.body = body.dump();
    return response;
}

GatewayHttpResponse MakeErrorResponse(ErrorCode code, const std::string& message)
{
    return MakeResponse(code, nlohmann::json{{"message", message}});
}

/**
 * @brief 失败响应体：{code,message[,result]}
 *
 * 失败结果通常很小，直接 parse 后作为 result 成员嵌入（无需成功路径那套零拷贝拼接）；
 * 为空或非法则省略 result。code 与状态码由 MakeResponse 统一写入。
 */
GatewayHttpResponse MakeExecutionErrorResponse(ErrorCode code, const std::string& message, std::string_view resultJson)
{
    nlohmann::json body;
    body["message"] = message;
    if (!resultJson.empty()) {
        nlohmann::json failureResult = nlohmann::json::parse(resultJson, nullptr, false);
        if (!failureResult.is_discarded()) {
            body["result"] = std::move(failureResult);
        }
    }
    return MakeResponse(code, std::move(body));
}

/** @brief HTTP method 不符响应：405 + code=1001 */
GatewayHttpResponse MakeMethodNotAllowedResponse()
{
    GatewayHttpResponse response = MakeErrorResponse(ErrorCode::kInvalidArgument, "HTTP method 不受支持");
    response.status = 405;
    return response;
}

/** @brief 未知路径响应（对齐原 brpc 未命中 restful 映射时的 404） */
GatewayHttpResponse MakeNotFoundResponse()
{
    GatewayHttpResponse response;
    response.status = 404;
    response.contentType = "text/plain";
    return response;
}

/**
 * @brief 写入 result 字段（复刻 protobuf JSON 语义：空字符串省略字段）
 * @return 成功结果无法作为 JSON object 表达时返回 false
 * @note 返回 false 时调用方必须产出明确错误，**不得静默写成空 object**：
 *   正常 Plugin 已在 Runtime 侧校验结果必为 object，走到这里说明远端协议异常或
 *   执行端口被替换，伪造一个成功空结果会隐藏数据损坏
 */
bool WriteResultField(nlohmann::json& body, const std::string& resultJson)
{
    if (resultJson.empty()) {
        return true;
    }
    const nlohmann::json result = nlohmann::json::parse(resultJson, nullptr, false);
    if (!result.is_object()) {
        return false;
    }
    body["result"] = result;
    return true;
}

/**
 * @brief 从原始 query string 提取参数值
 * @note job_id 为 UUID，不含需要百分号解码的字符，因此按原样返回
 */
std::string GetQueryParamValue(std::string_view query, std::string_view key)
{
    std::size_t position = 0;
    while (position <= query.size()) {
        const std::size_t pairEnd = query.find('&', position);
        const std::string_view pair =
            query.substr(position, pairEnd == std::string_view::npos ? pairEnd : pairEnd - position);
        const std::size_t equal = pair.find('=');
        if (equal != std::string_view::npos && pair.substr(0, equal) == key) {
            return std::string(pair.substr(equal + 1));
        }
        if (pairEnd == std::string_view::npos) {
            break;
        }
        position = pairEnd + 1;
    }
    return "";
}

/**
 * @brief 解析 JSON object 请求体
 * @param rawBody 原始请求体
 * @param payloadJson 解析成功时回填原始 JSON 文本
 * @param errorMessage 解析失败时回填中文错误信息
 */
bool ParseJsonObjectBody(const std::string& rawBody, std::string* payloadJson, std::string* errorMessage)
{
    const nlohmann::json payload = nlohmann::json::parse(rawBody, nullptr, false);
    if (payload.is_discarded()) {
        *errorMessage = "HTTP 请求体不是有效 JSON";
        return false;
    }
    if (!payload.is_object()) {
        *errorMessage = "HTTP 请求体必须是 JSON object";
        return false;
    }
    *payloadJson = rawBody;
    return true;
}

bool ParseNewRouteRequest(const GatewayHttpRequest& request, std::string_view suffix, std::string* routeKey,
                          std::string* payloadJson, std::string* errorMessage)
{
    if (request.path.find("//") != std::string::npos || !HasPrefixAndSuffix(request.path, kPluginPathPrefix, suffix)) {
        *errorMessage = "HTTP route 路径无效";
        return false;
    }
    *routeKey = ExtractPathValue(request.path, kPluginPathPrefix, suffix);
    if (!IsValidRouteKey(*routeKey)) {
        *errorMessage = "URL 中的 route_key 无效";
        return false;
    }
    return ParseJsonObjectBody(request.body, payloadJson, errorMessage);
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
 * @brief 将旧同步 HTTP 请求体（id + input_payload）转换为 route_key 与插件载荷
 * @param rawBody 原始请求体
 * @param workerService Worker 状态权威（提供模型索引）
 * @return 转换结果，成功时包含 route_key 和解包后的插件载荷
 */
LegacyCalculateResolution ParseLegacyCalculateRequest(const std::string& rawBody, const WorkerService& workerService)
{
    LegacyCalculateResolution resolution;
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

}  // namespace

HttpGateway::HttpGateway(WorkerService& workerService, JobService& jobService)
    : m_workerService(workerService), m_jobService(jobService)
{
}

void HttpGateway::RegisterRoutes(HttpServer& server)
{
    // 原 brpc restful 映射按 path 匹配、不区分 method，method 由各 handler 校验（405）。
    // 这里以 /api/dcp/v1/ 前缀对所有方法注册通配路由并转发到 Handle，由 Handle 内部
    // 完成等价的前缀/后缀匹配，多段 route_key（含 /）保持兼容。
    server.HandleAllMethods(R"(/api/dcp/v1/.*)",
                            [this](const httplib::Request& httpRequest, httplib::Response& httpResponse) {
                                GatewayHttpRequest request;
                                request.method = httpRequest.method;
                                request.path = httpRequest.path;
                                const std::size_t queryBegin = httpRequest.target.find('?');
                                if (queryBegin != std::string::npos) {
                                    request.query = httpRequest.target.substr(queryBegin + 1);
                                }
                                request.body = httpRequest.body;

                                GatewayHttpResponse response;
                                try {
                                    response = Handle(request);
                                } catch (const std::exception& error) {
                                    ERRLOG("北向 HTTP 请求处理异常: %s", error.what());
                                    response = MakeErrorResponse(ErrorCode::kInternal, "HTTP 网关内部错误");
                                } catch (...) {
                                    ERRLOG("北向 HTTP 请求处理发生未知异常");
                                    response = MakeErrorResponse(ErrorCode::kInternal, "HTTP 网关内部错误");
                                }

                                httpResponse.status = response.status;
                                if (!response.body.empty() || response.status == 200) {
                                    // 空成功结果也要原样转发；右值重载接管大结果字符串
                                    httpResponse.set_content(std::move(response.body), response.contentType);
                                }
                            });
}

GatewayHttpResponse HttpGateway::Handle(const GatewayHttpRequest& request)
{
    if (request.path == kPluginsPath) {
        // ListPlugins 不校验 method（沿用原实现行为）
        return HandleListPlugins();
    }
    if (IsNewCalculatePath(request.path) || request.path == kLegacyCalculatePath) {
        return HandleCalculate(request);
    }
    if (IsNewSubmitPath(request.path)) {
        return HandleSubmitJob(request);
    }
    if (request.path == kLegacyJobStatusPath || HasJobsPrefix(request.path)) {
        // /api/dcp/v1/jobs/* 整体兼容为 QueryJob（含 /jobs/{job_id} 与 /jobs/status）
        return HandleQueryJob(request);
    }
    return MakeNotFoundResponse();
}

GatewayHttpResponse HttpGateway::HandleSubmitJob(const GatewayHttpRequest& request)
{
    if (request.method != "POST") {
        return MakeMethodNotAllowedResponse();
    }

    std::string routeKey;
    std::string payloadJson;
    std::string parseError;
    if (!ParseNewRouteRequest(request, kNewJobSuffix, &routeKey, &payloadJson, &parseError)) {
        return MakeErrorResponse(ErrorCode::kInvalidArgument, parseError);
    }

    const RouteJobStartResult result = m_jobService.StartJob(routeKey, payloadJson);
    const ErrorCode code = JobStartCodeToErrorCode(result.code);
    nlohmann::json body;
    if (!result.message.empty()) {
        body["message"] = result.message;
    }
    if (!result.jobId.empty()) {
        body["job_id"] = result.jobId;
    }
    body["status"] = result.code == JobStartCode::kOk ? "PENDING" : "FAILED";
    return MakeResponse(code, std::move(body));
}

GatewayHttpResponse HttpGateway::HandleCalculate(const GatewayHttpRequest& request)
{
    if (request.method != "POST") {
        return MakeMethodNotAllowedResponse();
    }

    std::string routeKey;
    std::string payloadJson;
    if (IsNewCalculatePath(request.path)) {
        std::string parseError;
        if (!ParseNewRouteRequest(request, kNewCalculateSuffix, &routeKey, &payloadJson, &parseError)) {
            return MakeErrorResponse(ErrorCode::kInvalidArgument, parseError);
        }
    } else {
        // 旧同步入口：顶层 id + input_payload → route_key + data
        const LegacyCalculateResolution resolution = ParseLegacyCalculateRequest(request.body, m_workerService);
        if (!resolution.ok) {
            return MakeErrorResponse(resolution.errorCode, resolution.errorMessage);
        }
        routeKey = resolution.routeKey;
        payloadJson = resolution.payloadJson;
    }

    // D7: 同步计算经 JobService 统一路由
    const auto parsedRouteKey = execution_contract::RouteKey::Parse(routeKey);
    if (!parsedRouteKey.has_value()) {
        return MakeErrorResponse(ErrorCode::kInvalidArgument, "route_key 无效");
    }
    auto completion = std::make_shared<std::promise<execution_contract::ExecutionOutcome>>();
    auto future = completion->get_future();
    m_jobService.CalculateAsync(
        {*parsedRouteKey, std::move(payloadJson)},
        [completion](execution_contract::ExecutionOutcome outcome) { completion->set_value(std::move(outcome)); });
    auto result = future.get();
    const ErrorCode code = MapExecutionCodeToErrorCode(result.Code());
    const std::string_view resultJson = result.ResultJson();
    if (result.IsSucceeded()) {
        // 成功：不校验、不改写结果原文，直接转交 HTTP 响应
        GatewayHttpResponse response;
        response.status = 200;
        response.contentType = "application/json";
        response.body = std::move(result).TakeResultJson();
        return response;
    }
    // 失败：{code,message[,result]}；失败结果合法则原样附带，否则省略
    const bool carryResult = !resultJson.empty() && common::IsJsonObjectText(resultJson);
    return MakeExecutionErrorResponse(code, result.Message(), carryResult ? resultJson : std::string_view{});
}

GatewayHttpResponse HttpGateway::HandleQueryJob(const GatewayHttpRequest& request)
{
    if (request.method != "GET") {
        return MakeMethodNotAllowedResponse();
    }

    // 请求体可选；非空时必须是合法 JSON object（沿用原 json2pb 语义）
    std::string jobId;
    if (!request.body.empty()) {
        const nlohmann::json parsed = nlohmann::json::parse(request.body, nullptr, false);
        if (parsed.is_discarded() || !parsed.is_object()) {
            return MakeErrorResponse(ErrorCode::kInvalidArgument, "HTTP 请求体不是有效 JSON");
        }
        const auto jobIdIterator = parsed.find("job_id");
        if (jobIdIterator != parsed.end()) {
            if (!jobIdIterator->is_string()) {
                return MakeErrorResponse(ErrorCode::kInvalidArgument, "HTTP 请求体不是有效 JSON");
            }
            jobId = jobIdIterator->get<std::string>();
        }
    }

    // jobId 来源优先级：path > 请求体 > query string
    if (IsNewQueryPath(request.path)) {
        jobId = std::string(request.path.substr(kJobPathPrefix.size()));
    } else if (jobId.empty()) {
        jobId = GetQueryParamValue(request.query, "job_id");
    }

    const auto record = m_jobService.GetJob(jobId);
    if (!record.has_value()) {
        // found 为 false 时省略（protobuf 默认值省略），仅返回统一错误结构
        return MakeErrorResponse(ErrorCode::kNotFound, "Job 不存在");
    }

    nlohmann::json body;
    body["message"] = "查询成功";
    body["found"] = true;
    body["job_id"] = record->jobId;
    body["status"] = InternalJobStateToString(record->state);
    // 稳定 job error code：仅终态携带。不改 HTTP 状态码（查询成功 != Job 执行成功，
    // 且现有兼容接口不宜直接改状态码），使客户端能按机器可读码分支而不必解析文案
    if (record->executionCode.has_value()) {
        body["job_error_code"] = ExecutionCodeToStableString(*record->executionCode);
    }
    const double progress = static_cast<double>(record->progressPercent) / 100.0;
    if (progress != 0.0) {
        body["progress"] = progress;
    }
    if (!WriteResultField(body, record->resultJson)) {
        return MakeErrorResponse(ErrorCode::kInternal, "已保留的 Job 结果不是合法 JSON object");
    }
    if (!record->errorMessage.empty()) {
        body["error_message"] = record->errorMessage;
    }
    return MakeResponse(ErrorCode::kOk, std::move(body));
}

GatewayHttpResponse HttpGateway::HandleListPlugins()
{
    nlohmann::json body;
    body["message"] = "ok";
    const auto plugins = m_workerService.ListPlugins();
    if (!plugins.empty()) {
        nlohmann::json pluginList = nlohmann::json::array();
        for (const auto& plugin : plugins) {
            // /plugins JSON golden：id 为字符串、type 为枚举名、空 subtype 省略
            nlohmann::json entry;
            if (plugin.key.id != 0) {
                entry["id"] = std::to_string(plugin.key.id);
            }
            entry["type"] = std::string(PluginTypeJsonName(plugin.key.type));
            if (!plugin.key.subtype.empty()) {
                entry["subtype"] = plugin.key.subtype;
            }
            if (!plugin.name.empty()) {
                entry["name"] = plugin.name;
            }
            pluginList.push_back(std::move(entry));
        }
        body["plugins"] = std::move(pluginList);
    }
    return MakeResponse(ErrorCode::kOk, std::move(body));
}

}  // namespace dcp
