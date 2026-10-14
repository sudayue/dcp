/** @brief 公共文本身份与内容摘要的规范格式，不包含业务准入策略。 */
#ifndef DCP_CONTRACTS_VALUE_FORMAT_H
#define DCP_CONTRACTS_VALUE_FORMAT_H

#include <string_view>

namespace dcp {
/** @brief 1～128 字节的小写标识，首字符为字母，后续允许数字、点、下划线和连字符。 */
bool IsValidIdentifier(std::string_view value) noexcept;
/** @brief 1～128 字节的调用关联标识，每字节为 ASCII 33～126；不接纳空格、控制字符或非 ASCII。 */
bool IsValidRequestId(std::string_view value) noexcept;
/** @brief SHA-256 的 64 个小写十六进制字符表示。 */
bool IsCanonicalSha256(std::string_view value) noexcept;
}  // namespace dcp

#endif  // DCP_CONTRACTS_VALUE_FORMAT_H
