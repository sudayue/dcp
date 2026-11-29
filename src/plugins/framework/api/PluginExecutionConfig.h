#ifndef DCP_PLUGINS_FRAMEWORK_API_PLUGIN_EXECUTION_CONFIG_H
#define DCP_PLUGINS_FRAMEWORK_API_PLUGIN_EXECUTION_CONFIG_H

#include <cstddef>
#include <string_view>
#include <vector>

#include "contracts/PluginRegistration.h"

namespace dcp::plugin {
/** @brief 初始化作者资源时借用的有效操作、字节上限和活动执行额度。 */
struct PluginExecutionConfig
{
    std::vector<EnabledOperation> operations;
    std::size_t maxActiveExecutions = 1;

    const EnabledOperation* FindOperation(std::string_view name) const noexcept
    {
        for (const auto& enabled : operations) {
            if (enabled.operation.name == name) {
                return &enabled;
            }
        }
        return nullptr;
    }
};
}  // namespace dcp::plugin
#endif
