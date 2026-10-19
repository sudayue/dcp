/** @brief 插件语义版本的校验与排序；简写核心版本补零，构建元数据不参与优先级。 */
#ifndef DCP_CONTRACTS_PLUGIN_VERSION_H
#define DCP_CONTRACTS_PLUGIN_VERSION_H

#include <cstddef>
#include <string_view>

namespace dcp {
/** @brief 外部发布版本的字节上限，包含可选 V/v 前缀、预发布及构建标记。 */
inline constexpr std::size_t kMaxPluginVersionBytes = 128;
/** @brief 接受 1、1.0、1.0.0 及合法预发布/构建标记，允许 Model 的 V/v 前缀。 */
bool IsValidPluginVersion(std::string_view value) noexcept;
/** @brief 比较已经校验的版本；返回负数、零或正数，不转换有限宽度整数。 */
int ComparePluginVersions(std::string_view left, std::string_view right) noexcept;
struct PluginVersionLess
{
    bool operator()(std::string_view left, std::string_view right) const noexcept
    {
        return ComparePluginVersions(left, right) < 0;
    }
};
}  // namespace dcp

#endif
