/**
 * @file JsonObjectText.h
 * @brief 零建树的 JSON object 文本校验（header-only）
 *
 * 用于超大 JSON 文本的边界校验：只判定"顶层是否为一个合法的 JSON object"，
 * 不物化任何 DOM 节点，避免为尺寸/结构校验付出与文本体积成正比的内存与解析开销。
 */
#ifndef DCP_COMMON_JSON_JSON_OBJECT_TEXT_H
#define DCP_COMMON_JSON_JSON_OBJECT_TEXT_H

#include <string_view>

#include <nlohmann/json.hpp>

namespace dcp::common {
/**
 * @brief 无建树地校验 text 恰好是一个合法的 JSON object
 *
 * 空串、纯标量、数组、含尾部垃圾或任何语法错误均返回 false；合法 `{}` 返回 true。
 * `nlohmann::json::accept` 为严格模式：拒绝语法错误与尾部垃圾，且不构造 json 值，
 * 额外内存与文本大小无关（O(1)）；首字符嗅探补齐"顶层必须是 object"这一 accept 不回答的判定。
 *
 * @param text 待校验的 JSON 文本
 * @return 顶层为合法 JSON object 时为 true
 */
inline bool IsJsonObjectText(std::string_view text)
{
    const auto firstNonSpace = text.find_first_not_of(" \t\r\n");
    return firstNonSpace != std::string_view::npos && text[firstNonSpace] == '{' &&
           nlohmann::json::accept(text.begin(), text.end());
}
}  // namespace dcp::common

#endif  // DCP_COMMON_JSON_JSON_OBJECT_TEXT_H
