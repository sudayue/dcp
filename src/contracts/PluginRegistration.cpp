#include "PluginRegistration.h"

#include <algorithm>
#include <array>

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
    return left.maxActiveExecutions == right.maxActiveExecutions && left.maxQueuedTasks == right.maxQueuedTasks &&
           left.maxQueuedInputBytes == right.maxQueuedInputBytes && left.maxInputBytes == right.maxInputBytes &&
           left.maxResultBytes == right.maxResultBytes;
}
bool operator==(const EnabledOperation& left, const EnabledOperation& right) noexcept
{
    return left.operation == right.operation && left.maxInputBytes == right.maxInputBytes &&
           left.maxResultBytes == right.maxResultBytes;
}
bool operator==(const PluginAdvertisement& left, const PluginAdvertisement& right) noexcept
{
    return left.contract == right.contract && left.displayName == right.displayName &&
           left.publishedLimits == right.publishedLimits && left.enabledOperations == right.enabledOperations &&
           left.maxLiveSessions == right.maxLiveSessions && left.maxActiveExecutions == right.maxActiveExecutions;
}
bool operator!=(const PluginAdvertisement& left, const PluginAdvertisement& right) noexcept
{
    return !(left == right);
}
bool operator==(const PluginInstanceAdvertisement& left, const PluginInstanceAdvertisement& right) noexcept
{
    return left.instanceId == right.instanceId && left.rpcEndpoint == right.rpcEndpoint &&
           left.instanceName == right.instanceName && left.advertisement == right.advertisement &&
           left.processId == right.processId && left.processStartTicks == right.processStartTicks;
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
    // 完整合同已保证操作数有界且名称唯一；匹配位置同时确定启用项的去重位置。
    std::array<bool, kMaxPluginOperationCount> seen{};
    for (const auto& enabled : enabledOperations) {
        const auto* operation = FindPluginOperation(contract.operations, enabled.operation.name);
        if (operation && *operation == enabled.operation) {
            const auto operationIndex = static_cast<std::size_t>(operation - contract.operations.data());
            if (!seen[operationIndex] && enabled.maxInputBytes != 0 && enabled.maxResultBytes != 0 &&
                enabled.maxInputBytes <= publishedLimits.maxInputBytes &&
                enabled.maxResultBytes <= publishedLimits.maxResultBytes) {
                seen[operationIndex] = true;
                continue;
            }
        }
        return "启用操作重复、合同不属于发布或字节预算越界：" + enabled.operation.name;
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
    if (contract.release != selection.release) {
        return PluginCapabilityFailure::kContractNotFound;
    }
    const auto* operation = FindOperation(selection.operation);
    if (!operation) {
        if (!FindPluginOperation(contract.operations, selection.operation)) {
            return PluginCapabilityFailure::kContractNotFound;
        }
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
