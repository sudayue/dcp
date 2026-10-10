/** @brief 平台登记目录维护的发布记录与展示配置。 */
#ifndef DCP_PLATFORM_NODE_PLUGIN_PUBLICATION_H
#define DCP_PLATFORM_NODE_PLUGIN_PUBLICATION_H
#include <algorithm>
#include <limits>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <variant>
#include <vector>

#include "contracts/PluginContract.h"
namespace dcp {
enum class PluginCapabilityFailure
{
    kContractNotFound,
    kOperationDisabled,
    kBudgetUnsupported
};
using PluginCapabilityMatch = std::variant<const PluginOperation*, PluginCapabilityFailure>;
struct PluginPublication
{
    PluginRelease release;
    PluginMetadata metadata;
    std::vector<PluginOperation> operations;
    PluginCapacity limits;
    /** @brief 装配或登记边界建立有效定义，诊断包含出错字段；不持有运行生命周期。 */
    std::optional<std::string> Validate() const
    {
        if (auto error = ValidatePluginRelease(release)) {
            return error;
        }
        if (metadata.displayName.empty() || metadata.displayName.size() > 512 ||
            std::any_of(metadata.displayName.begin(), metadata.displayName.end(), [](unsigned char c) {
                return c < 32 || c == 127;
            })) {
            return "display_name 为空、过长或含控制字符";
        }
        if (PluginSourceName(metadata.source).empty() ||
            (metadata.source == PluginSource::kBuiltin && !metadata.adapter.empty()) ||
            (metadata.source == PluginSource::kExternal && !IsValidPluginId(metadata.adapter))) {
            return "source/adapter 声明非法";
        }
        if (operations.empty() || operations.size() > 64) {
            return "operations 必须包含 1～64 个操作";
        }
        std::set<std::string_view> names;
        for (const auto& operation : operations) {
            if (auto error = ValidatePluginOperation(operation)) {
                return error;
            }
            if (!names.insert(operation.name).second) {
                return "重复操作：" + operation.name;
            }
        }
        if (limits.maxRunning == 0 || (limits.maxQueued != 0 && limits.maxQueuedBytes == 0) ||
            limits.maxInputBytes == 0 || limits.maxResultBytes == 0) {
            return "资源上限的运行数、排队字节或输入/输出预算非法";
        }
        return std::nullopt;
    }
    /** @brief 精确的发布、操作和输入合同一致；实例启用与实际容量由调用场景另行判断。 */
    bool Matches(const PluginSelection& selection) const noexcept
    {
        if (release != selection.release) {
            return false;
        }
        const auto* operation = FindPluginOperation(operations, selection.operation);
        return operation && operation->input == selection.input;
    }
    /** @brief 目录根据已冻结实际能力解析一次操作，成功指针只借用当前发布记录。 */
    PluginCapabilityMatch CheckCapabilities(
        const std::vector<PluginOperationCapability>& enabled, const PluginSelection& selection, std::size_t inputBytes,
        std::size_t resultBytes
    ) const noexcept
    {
        if (release != selection.release) {
            return PluginCapabilityFailure::kContractNotFound;
        }
        const auto* operation = FindPluginOperation(operations, selection.operation);
        if (!operation || operation->input != selection.input) {
            return PluginCapabilityFailure::kContractNotFound;
        }
        const auto capability = std::find_if(enabled.begin(), enabled.end(), [&](const auto& value) {
            return value.operation == selection.operation;
        });
        if (capability == enabled.end()) {
            return PluginCapabilityFailure::kOperationDisabled;
        }
        if (resultBytes == 0 || inputBytes > capability->maxInputBytes || resultBytes > capability->maxResultBytes) {
            return PluginCapabilityFailure::kBudgetUnsupported;
        }
        return operation;
    }
    bool Supports(
        const PluginCapabilities& capabilities, const PluginSelection& selection, std::size_t inputBytes,
        std::size_t resultBytes
    ) const noexcept
    {
        return std::holds_alternative<const PluginOperation*>(
            CheckCapabilities(capabilities.enabledOperations, selection, inputBytes, resultBytes)
        );
    }
    /** @brief 同发布业务合同一致；展示名与实例配置上限允许不同。 */
    bool HasSameDefinition(const PluginPublication& other) const noexcept
    {
        return release == other.release && metadata.source == other.metadata.source &&
               metadata.adapter == other.metadata.adapter && operations == other.operations;
    }
};
inline bool operator==(const PluginPublication& left, const PluginPublication& right) noexcept
{
    return std::tie(left.release, left.metadata, left.operations, left.limits) ==
           std::tie(right.release, right.metadata, right.operations, right.limits);
}
inline bool operator!=(const PluginPublication& left, const PluginPublication& right) noexcept
{
    return !(left == right);
}
struct PluginAdvertisement
{
    PluginPublication definition;
    std::vector<PluginOperationCapability> enabledOperations;
    std::size_t maxLiveSessions = 0;
    /** @brief 验证发布与本实例启用子集、实际字节上限，默认值不会隐式启用操作。 */
    std::optional<std::string> Validate() const
    {
        if (auto error = definition.Validate()) {
            return error;
        }
        if (maxLiveSessions == 0 || enabledOperations.empty() ||
            enabledOperations.size() > definition.operations.size()) {
            return "实例启用操作或逻辑会话容量非法";
        }
        std::set<std::string_view> names;
        for (const auto& capability : enabledOperations) {
            if (!FindPluginOperation(definition.operations, capability.operation) ||
                !names.insert(capability.operation).second || capability.maxInputBytes == 0 ||
                capability.maxResultBytes == 0 || capability.maxInputBytes > definition.limits.maxInputBytes ||
                capability.maxResultBytes > definition.limits.maxResultBytes) {
                return "启用操作重复、不属于发布或字节预算越界：" + capability.operation;
            }
        }
        return std::nullopt;
    }
    bool Supports(const PluginSelection& selection, std::size_t inputBytes, std::size_t resultBytes) const noexcept
    {
        return std::holds_alternative<const PluginOperation*>(
            definition.CheckCapabilities(enabledOperations, selection, inputBytes, resultBytes)
        );
    }
};
inline bool operator==(const PluginAdvertisement& left, const PluginAdvertisement& right) noexcept
{
    return left.definition == right.definition && left.enabledOperations == right.enabledOperations &&
           left.maxLiveSessions == right.maxLiveSessions;
}
/** @brief 节点目录报告的真实实例，身份与冻结发布、能力分别持有。 */
struct PluginInstanceAdvertisement
{
    std::string instanceId;
    std::string rpcEndpoint;
    std::string instanceName;
    PluginAdvertisement advertisement;
};
inline bool operator==(const PluginInstanceAdvertisement& left, const PluginInstanceAdvertisement& right) noexcept
{
    return std::tie(left.instanceId, left.rpcEndpoint, left.instanceName, left.advertisement) ==
           std::tie(right.instanceId, right.rpcEndpoint, right.instanceName, right.advertisement);
}
inline bool operator!=(const PluginInstanceAdvertisement& left, const PluginInstanceAdvertisement& right) noexcept
{
    return !(left == right);
}
}  // namespace dcp
#endif  // DCP_PLATFORM_NODE_PLUGIN_PUBLICATION_H
