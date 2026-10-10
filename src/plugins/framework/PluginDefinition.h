/** @brief 加载器与宿主维护的包定义及允许配置上限。 */
#ifndef DCP_PLUGINS_FRAMEWORK_PLUGIN_DEFINITION_H
#define DCP_PLUGINS_FRAMEWORK_PLUGIN_DEFINITION_H
#include <algorithm>
#include <limits>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <vector>

#include "contracts/PluginContract.h"
namespace dcp::plugin {
struct PluginDefinition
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
    /** @brief 同发布业务合同一致；展示名与实例配置上限允许不同。 */
    bool HasSameDefinition(const PluginDefinition& other) const noexcept
    {
        return release == other.release && metadata.source == other.metadata.source &&
               metadata.adapter == other.metadata.adapter && operations == other.operations;
    }
};
inline bool operator==(const PluginDefinition& left, const PluginDefinition& right) noexcept
{
    return std::tie(left.release, left.metadata, left.operations, left.limits) ==
           std::tie(right.release, right.metadata, right.operations, right.limits);
}
inline bool operator!=(const PluginDefinition& left, const PluginDefinition& right) noexcept
{
    return !(left == right);
}
struct PluginHostAdvertisement
{
    PluginDefinition definition;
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
    /** @brief Runtime 已核对发布与 schema 后，只检查本实例的启用操作及真实字节预算。 */
    bool AllowsOperation(std::string_view name, std::size_t inputBytes, std::size_t resultBytes) const noexcept
    {
        return std::any_of(enabledOperations.begin(), enabledOperations.end(), [&](const auto& capability) {
            return capability.operation == name && inputBytes <= capability.maxInputBytes && resultBytes > 0 &&
                   resultBytes <= capability.maxResultBytes;
        });
    }
};
inline bool operator==(const PluginHostAdvertisement& left, const PluginHostAdvertisement& right) noexcept
{
    return left.definition == right.definition && left.enabledOperations == right.enabledOperations &&
           left.maxLiveSessions == right.maxLiveSessions;
}
}  // namespace dcp::plugin
#endif  // DCP_PLUGINS_FRAMEWORK_PLUGIN_DEFINITION_H
