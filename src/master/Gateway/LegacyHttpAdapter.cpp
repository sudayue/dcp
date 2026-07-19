/**
 * @file LegacyHttpAdapter.cpp
 * @brief 旧 plugin_id / id envelope 兼容 HTTP 适配器实现
 */

#include "LegacyHttpAdapter.h"

#include <cstdint>
#include <limits>
#include <string>

#include <nlohmann/json.hpp>

#include "Log/Log.h"
#include "Scheduler/LegacyRouteResolver.h"

namespace dcp {
namespace {

/** @brief 旧请求的路由目标（catalog id 或 plugin_id） */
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

void SetParseError(std::string* errorMessage, const std::string& message)
{
    if (errorMessage != nullptr) {
        *errorMessage = message;
    }
}

/**
 * @brief 解析新路由的原始插件载荷请求（URL wildcard 提供 plugin_id）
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
            if (catalogId < 0 || catalogId > std::numeric_limits<std::int32_t>::max()) {
                SetParseError(errorMessage, "id 必须是非负 int32 整数");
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
 */
bool ParseHttpJobRequest(brpc::Controller* controller, dcp::v1::JobRequest* request, std::string* errorMessage)
{
    if (!controller->http_request().unresolved_path().empty()) {
        return ParseRawPayloadRequest(controller, request, errorMessage);
    }
    return ParseLegacyJobEnvelope(controller, request, errorMessage);
}

bool ResolveLegacyRoute(const JobRouteTarget& target, const LegacyRouteResolver& resolver, std::string* routeKey,
                        LegacyRouteError* error, std::string* errorMessage)
{
    if (target.catalogId >= 0) {
        *routeKey = "model/" + std::to_string(target.catalogId);
        return true;
    }
    if (target.pluginId.empty()) {
        *error = LegacyRouteError::kInvalidArgument;
        *errorMessage = "旧请求缺少 id 或 plugin_id";
        return false;
    }
    const LegacyRouteLookupResult lookup = resolver.ResolvePluginRoute(target.pluginId);
    if (lookup.status == LegacyRouteLookupStatus::kNotFound) {
        *error = LegacyRouteError::kNotFound;
        *errorMessage = "旧 plugin_id 没有对应 route_key";
        return false;
    }
    if (lookup.status == LegacyRouteLookupStatus::kAmbiguous) {
        *error = LegacyRouteError::kConflict;
        *errorMessage = "旧 plugin_id 对应多个 route_key";
        return false;
    }
    *routeKey = lookup.routeKey;
    return true;
}

}  // namespace

LegacyHttpAdapter::LegacyHttpAdapter(LegacyRouteResolver* legacyResolver) : m_legacyResolver(legacyResolver) {}

LegacyRouteResolution LegacyHttpAdapter::TryResolveLegacy(brpc::Controller* controller,
                                                          const dcp::v1::JobRequest& request) const
{
    LegacyRouteResolution result;
    const bool isHttp = controller != nullptr && controller->has_http_request();
    dcp::v1::JobRequest parsedRequest;
    std::string parseError;
    const bool isParsed = !isHttp || ParseHttpJobRequest(controller, &parsedRequest, &parseError);
    if (!isParsed) {
        WARNLOG("HTTP 作业请求解析失败：%s", parseError.c_str());
        result.error = LegacyRouteError::kInvalidArgument;
        result.errorMessage = parseError;
        return result;
    }

    const auto& effectiveRequest = isHttp ? parsedRequest : request;
    const JobRouteTarget routeTarget = GetJobRouteTarget(effectiveRequest);
    if (!ResolveLegacyRoute(routeTarget, *m_legacyResolver, &result.routeKey, &result.error, &result.errorMessage)) {
        return result;
    }
    result.payloadJson = effectiveRequest.input_payload();
    result.ok = true;
    return result;
}

}  // namespace dcp
