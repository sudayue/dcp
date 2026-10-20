#ifndef DCP_PLUGINS_FRAMEWORK_EXECUTION_PLUGIN_INSTANCE_CONFIGURATION_H
#define DCP_PLUGINS_FRAMEWORK_EXECUTION_PLUGIN_INSTANCE_CONFIGURATION_H

#include <chrono>
#include <cstddef>
#include <string>

#include "contracts/PluginContract.h"

namespace dcp::plugin {
/** @brief 已在实例装配边界接纳的唯一有效配置；运行期间只读。
 * definition 保留完整发布声明，capabilities/limits 表达实际启用能力和容量，不保存运行计数。
 * 正式入口由 PreparePluginInstance 建立；内部机制不得另行派生实例政策。
 */
struct PluginInstanceConfiguration
{
    PluginAdvertisement advertisement;
    std::string instanceId;
    std::string instanceName;
    PluginCapacity limits;
    std::size_t maxRetainedInputSize = 64 * 1024 * 1024;
    std::size_t allowedThreads = 1;
    std::size_t maxCallInputSize = 64 * 1024 * 1024;
    std::size_t maxCallWindow = 4;
    std::chrono::milliseconds executionTimeout{120000};
    std::chrono::milliseconds shutdownTimeout{5000};

    /** @brief 仅按实际启用操作查询机制，不把加载器提供的额外实现当成启用能力。 */
    bool Enables(PluginOperationKind kind) const noexcept
    {
        for (const auto& capability : advertisement.capabilities.enabledOperations) {
            const auto* operation = FindPluginOperation(advertisement.definition.operations, capability.operation);
            if (operation && operation->kind == kind) {
                return true;
            }
        }
        return false;
    }
};
}  // namespace dcp::plugin
#endif
