#ifndef DCP_FAST_ACOUSTIC_RESULT_REQUEST_H
#define DCP_FAST_ACOUSTIC_RESULT_REQUEST_H

#include <algorithm>
#include <limits>
#include <stdexcept>
#include <string>

#include <nlohmann/json.hpp>

#include "AcousticResultFormat.h"

namespace fast_acoustic_result {
/** @brief 从实际发送的物理请求读取固定profile；不估算声线、不执行物理计算。 */
inline RequestContext ReadRequestContext(const nlohmann::json& input)
{
    if (!input.is_object())
        throw std::invalid_argument("物理JSON根节点必须为对象");
    if (input.contains("ResultFormat"))
        throw std::invalid_argument("ResultFormat已移除，本操作仅支持binary结果");
    RequestContext result;
    result.mode = ReadMode(input.value("RunType", std::string("Coherent")));
    const auto axis = [&](const char* key, const char* count, std::uint32_t fallback) {
        if (!input.contains(key))
            return fallback;
        const auto& value = input.at(key);
        if (!value.is_array() && (!value.is_object() || !value.contains(count) || !value.at(count).is_number_integer()))
            throw std::invalid_argument("接收网格必须为数组或带整数数量的对象");
        const auto size =
            value.is_array() ? static_cast<std::int64_t>(value.size()) : value.at(count).get<std::int64_t>();
        if (size <= 0 || size > std::numeric_limits<int>::max())
            throw std::invalid_argument("接收网格数量无效");
        return static_cast<std::uint32_t>(size);
    };
    result.depthCount = axis("RecvDepth", "NRz", 11);
    result.rangeCount = axis("RecvRange", "NRr", 10);
    if (input.contains("freq") && input.at("freq").is_array()) {
        const auto size = input.at("freq").size();
        if (!size || size > static_cast<std::size_t>(std::numeric_limits<int>::max()))
            throw std::invalid_argument("频率数量无效");
        result.frequencyCount = static_cast<std::uint32_t>(size);
    }
    if (input.contains("ResultParts")) {
        const auto& selected = input.at("ResultParts");
        if (!selected.is_array())
            throw std::invalid_argument("ResultParts必须为数组");
        result.parts.clear();
        for (const auto& value : selected) {
            if (!value.is_string())
                throw std::invalid_argument("ResultParts必须为结果名称数组");
            result.parts.push_back(ReadKind(value.get_ref<const std::string&>()));
        }
    } else {
        result.parts = DefaultParts(result.mode, result.frequencyCount);
    }
    std::sort(result.parts.begin(), result.parts.end());
    ValidateContext(result);
    return result;
}
}  // namespace fast_acoustic_result
#endif
