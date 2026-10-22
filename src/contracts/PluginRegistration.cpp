#include "PluginRegistration.h"

#include <algorithm>
#include <set>
#include <tuple>

namespace dcp {
std::optional<std::string> PluginPublishedLimits::Validate() const
{
    if (maxActiveExecutions == 0 || (maxQueuedTasks != 0 && maxQueuedInputBytes == 0) || maxInputBytes == 0 ||
        maxResultBytes == 0) {
        return "发布部署上限的活动数、排队字节或输入/输出预算非法";
    }
    return std::nullopt;
}
bool operator==(const PluginPublishedLimits& left, const PluginPublishedLimits& right) noexcept
{
    return std::tie(
               left.maxActiveExecutions, left.maxQueuedTasks, left.maxQueuedInputBytes, left.maxInputBytes,
               left.maxResultBytes
           ) ==
           std::tie(
               right.maxActiveExecutions, right.maxQueuedTasks, right.maxQueuedInputBytes, right.maxInputBytes,
               right.maxResultBytes
           );
}
bool operator==(const EnabledOperation& left, const EnabledOperation& right) noexcept
{
    return left.operation == right.operation && left.maxInputBytes == right.maxInputBytes &&
           left.maxResultBytes == right.maxResultBytes;
}
bool operator==(const PluginAdvertisement& left, const PluginAdvertisement& right) noexcept
{
    return std::tie(
               left.contract, left.displayName, left.publishedLimits, left.enabledOperations, left.maxLiveSessions,
               left.maxActiveExecutions
           ) ==
           std::tie(
               right.contract, right.displayName, right.publishedLimits, right.enabledOperations, right.maxLiveSessions,
               right.maxActiveExecutions
           );
}
bool operator!=(const PluginAdvertisement& left, const PluginAdvertisement& right) noexcept
{
    return !(left == right);
}
bool operator==(const PluginInstanceAdvertisement& left, const PluginInstanceAdvertisement& right) noexcept
{
    return std::tie(
               left.instanceId, left.rpcEndpoint, left.instanceName, left.advertisement, left.processId,
               left.processStartTicks
           ) ==
           std::tie(
               right.instanceId, right.rpcEndpoint, right.instanceName, right.advertisement, right.processId,
               right.processStartTicks
           );
}
bool operator!=(const PluginInstanceAdvertisement& left, const PluginInstanceAdvertisement& right) noexcept
{
    return !(left == right);
}
std::optional<std::string> PluginAdvertisement::Validate() const
{
    if (auto error = contract.Validate()) {
        return error;
    }
    if (auto error = publishedLimits.Validate()) {
        return error;
    }
    if (displayName.size() > kMaxPluginDisplayNameBytes) {
        return "display_name 超过 512 字节";
    }
    if (maxLiveSessions == 0 || maxActiveExecutions == 0 || maxActiveExecutions > publishedLimits.maxActiveExecutions ||
        enabledOperations.empty() || enabledOperations.size() > contract.operations.size()) {
        return "实例启用操作、活动数或逻辑会话容量非法";
    }
    std::set<std::string_view> names;
    for (const auto& enabled : enabledOperations) {
        const auto* operation = FindPluginOperation(contract.operations, enabled.operation.name);
        if (!operation || !(*operation == enabled.operation) || !names.insert(enabled.operation.name).second ||
            enabled.maxInputBytes == 0 || enabled.maxResultBytes == 0 ||
            enabled.maxInputBytes > publishedLimits.maxInputBytes ||
            enabled.maxResultBytes > publishedLimits.maxResultBytes) {
            return "启用操作重复、合同不属于发布或字节预算越界：" + enabled.operation.name;
        }
    }
    return std::nullopt;
}
const EnabledOperation* PluginAdvertisement::FindOperation(std::string_view name) const noexcept
{
    const auto found = std::find_if(enabledOperations.begin(), enabledOperations.end(), [name](const auto& value) {
        return value.operation.name == name;
    });
    return found == enabledOperations.end() ? nullptr : &*found;
}
PluginCapabilityMatch PluginAdvertisement::CheckCapabilities(const PluginSelection& selection, std::size_t inputSize)
    const noexcept
{
    if (!contract.Matches(selection)) {
        return PluginCapabilityFailure::kContractNotFound;
    }
    const auto* operation = FindOperation(selection.operation);
    if (!operation) {
        return PluginCapabilityFailure::kOperationDisabled;
    }
    if (inputSize > operation->maxInputBytes) {
        return PluginCapabilityFailure::kInputTooLarge;
    }
    return operation;
}
bool PluginAdvertisement::Supports(const PluginSelection& selection, std::size_t inputSize) const noexcept
{
    return std::holds_alternative<const EnabledOperation*>(CheckCapabilities(selection, inputSize));
}
bool PluginAdvertisement::AllowsOperation(std::string_view name, std::size_t inputSize) const noexcept
{
    const auto* operation = FindOperation(name);
    return operation && inputSize <= operation->maxInputBytes;
}
}  // namespace dcp
