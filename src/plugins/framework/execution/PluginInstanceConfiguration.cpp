#include "PluginInstanceConfiguration.h"

#include <limits>

#include "plugins/framework/api/Plugin.h"

namespace dcp::plugin {
std::optional<std::string> PluginRuntimeConfiguration::Validate(const PluginPublication& plugin) const
{
    if (const auto error = Advertise(plugin).Validate()) {
        return error;
    }
    const auto& limits = plugin.PublishedLimits();
    if (maxQueuedTasks > limits.maxQueuedTasks || maxQueuedInputBytes > limits.maxQueuedInputBytes ||
        (maxQueuedTasks != 0 && maxQueuedInputBytes == 0) ||
        author.maxActiveExecutions > std::numeric_limits<std::size_t>::max() - maxQueuedTasks) {
        return "实际排队预算无效或超过发布上限";
    }
    if (maxLiveSessions > 65536 || maxRetainedInputBytes == 0 || allowedThreads == 0) {
        return "实际会话、输入总额或线程预算无效";
    }
    if (maxCallInputBytes == 0 || maxCallInputBytes > maxRetainedInputBytes || maxCallWindow == 0 ||
        maxCallWindow > 1024) {
        return "子调用输入或窗口预算无效";
    }
    if (executionTimeout.count() < 0 || shutdownTimeout.count() <= 0) {
        return "执行或停止期限无效";
    }
    return std::nullopt;
}

PluginAdvertisement PluginRuntimeConfiguration::Advertise(const PluginPublication& plugin) const
{
    return {plugin.Contract(), std::string(plugin.DisplayName()), plugin.PublishedLimits(), author.operations,
            maxLiveSessions,   author.maxActiveExecutions};
}
}  // namespace dcp::plugin
