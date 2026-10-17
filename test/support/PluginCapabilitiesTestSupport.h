/** @brief 测试夹具显式填写实例能力；生产默认配置由宿主维护。 */
#ifndef DCP_TEST_SUPPORT_PLUGIN_CAPABILITIES_TEST_SUPPORT_H
#define DCP_TEST_SUPPORT_PLUGIN_CAPABILITIES_TEST_SUPPORT_H
#include <limits>
#include <stdexcept>

#include "contracts/PluginContract.h"

namespace dcp::test {
inline PluginDefinition Definition(const PluginDefinition& value)
{
    return value;
}

inline PluginCapabilities EnabledCapabilities(const PluginDefinition& definition)
{
    PluginCapabilities capabilities;
    capabilities.maxRunning = definition.limits.maxRunning;
    if (definition.limits.maxRunning > std::numeric_limits<std::size_t>::max() - definition.limits.maxQueued) {
        throw std::invalid_argument("测试实例会话容量相加越界");
    }
    capabilities.maxLiveSessions = definition.limits.maxRunning + definition.limits.maxQueued;
    for (const auto& operation : definition.operations) {
        capabilities.enabledOperations.push_back(
            {operation.name, definition.limits.maxInputSize, definition.limits.maxResultSize}
        );
    }
    return capabilities;
}
template <typename TCommand>
TCommand EnabledRegistration(TCommand command)
{
    if (command.advertisement.capabilities.maxLiveSessions == 0) {
        command.advertisement.capabilities = EnabledCapabilities(command.advertisement.definition);
    }
    return command;
}
}  // namespace dcp::test

#endif  // DCP_TEST_SUPPORT_PLUGIN_CAPABILITIES_TEST_SUPPORT_H
