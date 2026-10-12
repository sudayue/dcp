/** @brief 不包含发布、端点或运行状态的逻辑插件身份。 */
#ifndef DCP_CONTRACTS_PLUGIN_ID_H
#define DCP_CONTRACTS_PLUGIN_ID_H

#include <optional>
#include <string>
#include <string_view>

namespace dcp {
class PluginId final
{
public:
    /** @brief 接管规范标识；格式非法时抛出 std::invalid_argument，不自动改写身份。 */
    explicit PluginId(std::string value);
    /** @brief 解析外部标识，格式非法返回缺失。 */
    static std::optional<PluginId> Parse(std::string_view value);
    /** @brief 借用序列化文本；借用不得超过本对象寿命。 */
    const std::string& Value() const noexcept { return m_value; }
    bool operator==(const PluginId& other) const noexcept { return m_value == other.m_value; }
    bool operator!=(const PluginId& other) const noexcept { return !(*this == other); }
    bool operator<(const PluginId& other) const noexcept { return m_value < other.m_value; }

private:
    std::string m_value;
};

/** @brief 从目录组合键构造 Model 身份；类型按 ASCII 归一化为小写，ID 规范为正十进制。
 * 原 JSON 字段由目录保留；无效字段或组合标识超限返回缺失。
 */
std::optional<PluginId> MakeModelPluginId(std::string_view functionType, std::string_view modelId);
}  // namespace dcp

#endif  // DCP_CONTRACTS_PLUGIN_ID_H
