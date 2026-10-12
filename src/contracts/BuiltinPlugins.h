/** @brief 内置插件逻辑身份及唯一 HTTP 别名；不维护运行实例或发布选择。 */
#ifndef DCP_CONTRACTS_BUILTIN_PLUGINS_H
#define DCP_CONTRACTS_BUILTIN_PLUGINS_H

#include <optional>
#include <string_view>

#include "PluginId.h"

namespace dcp::builtin {
inline const PluginId kAcoustic{"dcp.acoustic"};

/** @brief 从公开 HTTP 别名取得内置逻辑身份；非内置别名返回缺失。 */
inline std::optional<PluginId> FindPlugin(std::string_view name)
{
    if (name == "acoustic") {
        return kAcoustic;
    }
    return std::nullopt;
}
}  // namespace dcp::builtin

#endif  // DCP_CONTRACTS_BUILTIN_PLUGINS_H
