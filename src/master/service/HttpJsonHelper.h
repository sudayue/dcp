/**
 * @file HttpJsonHelper.h
 * @brief HTTP JSON 响应统一后处理工具
 *
 * 解决 brpc json2pb 将 proto string 字段自动转义为 JSON 字符串的问题。
 * 通过 ProtoMessageToJson → nlohmann::json 后处理 → response_attachment 的流程，
 * 将指定字段的内容从 JSON 字符串转为原生 JSON 对象/数组。
 *
 * 使用方式：在 HTTP 接口方法末尾调用 WriteHttpJsonResponse()，传入需解转义的字段路径。
 */

#ifndef DCP_MASTER_SERVICE_HTTP_JSON_HELPER_H
#define DCP_MASTER_SERVICE_HTTP_JSON_HELPER_H

#include <string>
#include <vector>

#include <brpc/controller.h>
#include <brpc/json2pb/pb_to_json.h>
#include <nlohmann/json.hpp>

namespace dcp {

namespace detail {

/// 对 JSON 对象中指定路径的字段做「解转义」：若字段值是字符串，尝试解析为 JSON 并原地替换
inline void UnescapeJsonField(nlohmann::json& j, const std::string& fieldPath)
{
    size_t dotPos = fieldPath.find('.');
    std::string firstKey = fieldPath.substr(0, dotPos);
    std::string restPath = (dotPos != std::string::npos) ? fieldPath.substr(dotPos + 1) : "";

    if (restPath.empty()) {
        // 简单字段：j["result"] 从字符串解析为 JSON 值
        if (j.contains(firstKey) && j[firstKey].is_string()) {
            try {
                j[firstKey] = nlohmann::json::parse(j[firstKey].get<std::string>());
            } catch (const nlohmann::json::parse_error&) {
                // 解析失败则保持原字符串，不破坏数据
            }
        }
    } else {
        // 嵌套字段：j["models"][*]["model_info"]，firstKey 对应 repeated 数组
        if (j.contains(firstKey) && j[firstKey].is_array()) {
            for (auto& item : j[firstKey]) {
                if (item.contains(restPath) && item[restPath].is_string()) {
                    try {
                        item[restPath] = nlohmann::json::parse(item[restPath].get<std::string>());
                    } catch (const nlohmann::json::parse_error&) {
                        // 解析失败则保持原字符串
                    }
                }
            }
        }
    }
}

}  // namespace detail

/**
 * @brief 将 proto 响应序列化为 JSON，对指定字段解转义后写入 HTTP response_attachment
 *
 * brpc 会优先发送 response_attachment() 的内容（跳过 proto 再序列化），
 * 从而实现原生 JSON 输出。
 *
 * @param cntl           brpc Controller（非 HTTP 请求时直接返回不做处理）
 * @param response       已填充的 protobuf 响应消息
 * @param rawJsonFields  需解转义的字段路径，支持两种格式：
 *                       - "result"             → 顶层 string 字段
 *                       - "models.model_info" → repeated 数组中每个元素的 string 字段
 */
template <typename TResponse>
void WriteHttpJsonResponse(brpc::Controller* cntl,
                           const TResponse& response,
                           const std::vector<std::string>& rawJsonFields = {})
{
    if (cntl == nullptr || !cntl->has_http_request()) {
        return;
    }

    // 1. Proto → JSON（使用 brpc 标准序列化）
    std::string pbJson;
    json2pb::Pb2JsonOptions options;
    options.enum_option = json2pb::OUTPUT_ENUM_BY_NAME;
    if (!json2pb::ProtoMessageToJson(response, &pbJson, options)) {
        return;  // 序列化失败，回退到 brpc 默认行为
    }

    // 2. 后处理：将指定字段从转义字符串转为原生 JSON
    nlohmann::json j;
    try {
        j = nlohmann::json::parse(pbJson);
    } catch (const nlohmann::json::parse_error&) {
        return;  // JSON 解析异常，回退到 brpc 默认行为
    }
    for (const auto& path : rawJsonFields) {
        detail::UnescapeJsonField(j, path);
    }

    // 3. 写入 response_attachment，brpc 直接发送（跳过 proto 再序列化）
    cntl->response_attachment().append(j.dump());
    cntl->http_response().set_content_type("application/json");
}

}  // namespace dcp

#endif  // DCP_MASTER_SERVICE_HTTP_JSON_HELPER_H
