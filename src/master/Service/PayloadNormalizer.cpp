/**
 * @file service/PayloadNormalizer.cpp
 * @brief HTTP body 预规范化实现
 */

#include "PayloadNormalizer.h"

#include <nlohmann/json.hpp>

namespace dcp {

std::string NormalizeInputPayload(const std::string& rawBody)
{
    if (rawBody.empty()) {
        return rawBody;
    }

    try {
        nlohmann::json body = nlohmann::json::parse(rawBody);
        auto it = body.find("input_payload");
        if (it != body.end() && (it->is_object() || it->is_array())) {
            *it = it->dump();  // 序列化为 JSON string
        }
        return body.dump();
    } catch (const nlohmann::json::exception&) {
        // 解析失败则返回原始 body，让 json2pb 按原有逻辑报错
        return rawBody;
    }
}

}  // namespace dcp
