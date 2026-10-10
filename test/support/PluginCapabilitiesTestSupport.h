/** @brief 测试夹具显式填写实例能力；生产默认配置由宿主维护。 */
#ifndef DCP_TEST_SUPPORT_PLUGIN_CAPABILITIES_TEST_SUPPORT_H
#define DCP_TEST_SUPPORT_PLUGIN_CAPABILITIES_TEST_SUPPORT_H
#include <limits>
#include <stdexcept>

#include "contracts/PluginContract.h"
#include "plugins/framework/PluginDefinition.h"

namespace dcp::test {
template <typename TDefinition>
plugin::PluginDefinition Definition(const TDefinition& value)
{
    return {value.release, value.metadata, value.operations, value.limits};
}

template <typename TDefinition>
PluginCapabilities EnabledCapabilities(const TDefinition& definition)
{
    PluginCapabilities capabilities;
    if (definition.limits.maxRunning > std::numeric_limits<std::size_t>::max() - definition.limits.maxQueued) {
        throw std::invalid_argument("测试实例会话容量相加越界");
    }
    capabilities.maxLiveSessions = definition.limits.maxRunning + definition.limits.maxQueued;
    for (const auto& operation : definition.operations) {
        capabilities.enabledOperations.push_back(
            {operation.name, definition.limits.maxInputBytes, definition.limits.maxResultBytes}
        );
    }
    return capabilities;
}
template <typename TCommand>
TCommand EnabledRegistration(TCommand command)
{
    if (!command.policy) {
        command.policy = EnabledCapabilities(command.descriptor);
    }
    return command;
}
}  // namespace dcp::test

#endif  // DCP_TEST_SUPPORT_PLUGIN_CAPABILITIES_TEST_SUPPORT_H
