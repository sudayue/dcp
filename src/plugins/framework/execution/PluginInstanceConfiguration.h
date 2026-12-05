#ifndef DCP_PLUGINS_FRAMEWORK_EXECUTION_PLUGIN_INSTANCE_CONFIGURATION_H
#define DCP_PLUGINS_FRAMEWORK_EXECUTION_PLUGIN_INSTANCE_CONFIGURATION_H

#include <chrono>
#include <cstddef>
#include <optional>
#include <string>

#include "contracts/PluginRegistration.h"
#include "plugins/framework/api/PluginExecutionConfig.h"

namespace dcp::plugin {
class PluginPublication;

/** @brief 运行时代次的有效预算，作者资源只借用其中的 author。 */
struct PluginRuntimeConfiguration
{
    PluginExecutionConfig author;
    std::size_t maxLiveSessions = 64;
    std::size_t maxQueuedTasks = 64;
    std::size_t maxQueuedInputBytes = 64 * 1024 * 1024;
    std::size_t maxRetainedInputBytes = 64 * 1024 * 1024;
    std::size_t allowedThreads = 1;
    std::size_t maxCallInputBytes = 64 * 1024 * 1024;
    std::size_t maxCallWindow = 4;
    std::chrono::milliseconds executionTimeout{120000};
    std::chrono::milliseconds shutdownTimeout{5000};

    /** @brief 校验有效预算与插件发布的关系，失败时返回诊断。 */
    std::optional<std::string> Validate(const PluginPublication& plugin) const;
    /** @brief 从有效预算和发布生成登记投影。 */
    PluginAdvertisement Advertise(const PluginPublication& plugin) const;
};

/** @brief 本代唯一有效执行配置与进程身份；登记投影不作为运行配置。 */
struct PluginInstanceConfiguration
{
    PluginRuntimeConfiguration execution;
    std::string instanceId;
    std::string instanceName;
};
}  // namespace dcp::plugin
#endif
