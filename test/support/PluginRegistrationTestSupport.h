/** @brief 测试夹具显式建立完整操作和实例配置；生产配置由插件宿主维护。 */
#ifndef DCP_TEST_SUPPORT_PLUGIN_REGISTRATION_TEST_SUPPORT_H
#define DCP_TEST_SUPPORT_PLUGIN_REGISTRATION_TEST_SUPPORT_H

#include <atomic>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

#include "contracts/PluginRegistration.h"

namespace dcp::test {
inline constexpr PluginPublishedLimits kTestPublishedLimits{
    1, 64, 64 * 1024 * 1024, 16 * 1024 * 1024, 64 * 1024 * 1024
};

inline PluginAdvertisement MakePublication(
    PluginRelease release, std::string displayName, std::vector<PluginOperation> operations,
    PluginPublishedLimits limits = kTestPublishedLimits
)
{
    PluginAdvertisement value;
    value.contract = {std::move(release), std::move(operations)};
    value.displayName = std::move(displayName);
    value.publishedLimits = limits;
    return value;
}

/** @brief 测试用单操作配置；合同直接取自完整发布，不靠名字建立不完整启用记录。 */
inline PluginAdvertisement ConfigureSingleOperation(
    PluginAdvertisement value, std::string_view name, std::size_t inputBytes, std::size_t resultBytes,
    std::size_t sessions = 1
)
{
    const auto* operation = FindPluginOperation(value.contract.operations, name);
    if (!operation) {
        throw std::invalid_argument("测试操作不属于发布合同");
    }
    value.enabledOperations = {{*operation, inputBytes, resultBytes}};
    value.maxActiveExecutions = 1;
    value.maxLiveSessions = sessions;
    return value;
}

inline PluginAdvertisement EnableAllOperations(PluginAdvertisement advertisement)
{
    const auto& limits = advertisement.publishedLimits;
    if (limits.maxActiveExecutions > std::numeric_limits<std::size_t>::max() - limits.maxQueuedTasks) {
        throw std::invalid_argument("测试实例会话容量相加越界");
    }
    advertisement.maxActiveExecutions = limits.maxActiveExecutions;
    advertisement.maxLiveSessions = limits.maxActiveExecutions + limits.maxQueuedTasks;
    advertisement.enabledOperations.clear();
    for (const auto& operation : advertisement.contract.operations) {
        advertisement.enabledOperations.push_back({operation, limits.maxInputBytes, limits.maxResultBytes});
    }
    return advertisement;
}
template <typename TCommand>
TCommand EnabledRegistration(TCommand command)
{
    if (command.advertisement.maxLiveSessions == 0) {
        command.advertisement = EnableAllOperations(std::move(command.advertisement));
    }
    return command;
}
/** @brief 夹具通过正式申请/提交入口建立新登记，不绕过会话准入。 */
template <typename TDirectory>
auto RegisterPlugin(TDirectory& directory, PluginInstanceAdvertisement command)
{
    static std::atomic<std::uint64_t> attempts{0};
    const auto attemptId = "test-attempt-" + std::to_string(attempts.fetch_add(1));
    auto opened = directory.BeginRegistration({command.instanceId, command.rpcEndpoint, attemptId});
    if (!opened.success) {
        using Result = decltype(directory.RegisterPlugin(std::string_view{}, std::move(command)));
        Result result;
        result.status = decltype(result.status)::kConflict;
        result.message = std::move(opened.message);
        return result;
    }
    return directory.RegisterPlugin(opened.sessionId, std::move(command));
}
}  // namespace dcp::test
#endif  // DCP_TEST_SUPPORT_PLUGIN_REGISTRATION_TEST_SUPPORT_H
