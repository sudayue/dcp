#include "PluginContract.h"

#include <algorithm>
#include <set>
#include <tuple>

#include "ValueFormat.h"
namespace dcp {
namespace {
/** 实际启用与字节预算由同一规则判断，发布/schema 匹配仍由定义维护。 */
std::optional<PluginCapabilityFailure> CheckOperationCapability(
    const std::vector<PluginOperationCapability>& enabled, std::string_view name, std::size_t inputBytes,
    std::size_t resultBytes
) noexcept
{
    const auto capability =
        std::find_if(enabled.begin(), enabled.end(), [name](const auto& value) { return value.operation == name; });
    if (capability == enabled.end()) {
        return PluginCapabilityFailure::kOperationDisabled;
    }
    if (resultBytes == 0 || inputBytes > capability->maxInputBytes || resultBytes > capability->maxResultBytes) {
        return PluginCapabilityFailure::kBudgetUnsupported;
    }
    return std::nullopt;
}

bool IsValidText(std::string_view value, std::size_t maxBytes) noexcept
{
    return !value.empty() && value.size() <= maxBytes &&
           std::none_of(value.begin(), value.end(), [](unsigned char c) { return c < 32 || c == 127; });
}
}  // namespace
bool operator==(const PluginOperation& left, const PluginOperation& right) noexcept
{
    return left.name == right.name && left.input == right.input && left.output == right.output &&
           left.kind == right.kind && left.visibility == right.visibility;
}

bool operator==(const PluginCapacity& left, const PluginCapacity& right) noexcept
{
    return std::tie(left.maxRunning, left.maxQueued, left.maxQueuedBytes, left.maxInputBytes, left.maxResultBytes) ==
           std::tie(right.maxRunning, right.maxQueued, right.maxQueuedBytes, right.maxInputBytes, right.maxResultBytes);
}

bool IsValidPluginVersion(std::string_view value) noexcept
{
    if (!IsValidText(value, 128)) {
        return false;
    }
    return std::all_of(value.begin(), value.end(), [](unsigned char character) {
        return character > 32 && character < 127 && character != '/' && character != '\\';
    });
}

bool operator==(const PluginOperationCapability& left, const PluginOperationCapability& right) noexcept
{
    return left.operation == right.operation && left.maxInputBytes == right.maxInputBytes &&
           left.maxResultBytes == right.maxResultBytes;
}

bool operator==(const PluginCapabilities& left, const PluginCapabilities& right) noexcept
{
    return left.maxLiveSessions == right.maxLiveSessions && left.enabledOperations == right.enabledOperations;
}
bool operator==(const PluginRelease& left, const PluginRelease& right) noexcept
{
    return std::tie(left.pluginId, left.version, left.packageDigest) ==
           std::tie(right.pluginId, right.version, right.packageDigest);
}
bool operator!=(const PluginRelease& left, const PluginRelease& right) noexcept
{
    return !(left == right);
}

bool operator==(const PluginSelection& left, const PluginSelection& right) noexcept
{
    return left.release == right.release && left.operation == right.operation && left.input == right.input;
}
bool operator!=(const PluginSelection& left, const PluginSelection& right) noexcept
{
    return !(left == right);
}
std::optional<std::string> ValidatePluginRelease(const PluginRelease& release)
{
    if (!IsValidIdentifier(release.pluginId)) {
        return "plugin_id 必须为 1～128 字节的小写标识";
    }
    if (!IsValidPluginVersion(release.version)) {
        return "version 必须为不含空白或路径的有限版本文本";
    }
    if (!IsCanonicalSha256(release.packageDigest)) {
        return "package_digest 必须为小写 SHA-256";
    }
    return std::nullopt;
}
std::optional<std::string> ValidatePluginOperation(const PluginOperation& operation)
{
    if (!IsValidIdentifier(operation.name)) {
        return "operation.name 必须为合法标识";
    }
    if (auto error = ValidatePayloadSchema(operation.input)) {
        return "operation " + operation.name + " 输入：" + *error;
    }
    if (auto error = ValidatePayloadSchema(operation.output)) {
        return "operation " + operation.name + " 输出：" + *error;
    }
    if (operation.kind != PluginOperationKind::kCompute && operation.kind != PluginOperationKind::kWorkflow) {
        return "operation.kind 未知";
    }
    if (operation.visibility != PluginOperationVisibility::kPublic &&
        operation.visibility != PluginOperationVisibility::kInternal) {
        return "operation.visibility 未知";
    }
    return std::nullopt;
}
const PluginOperation* FindPluginOperation(
    const std::vector<PluginOperation>& operations, std::string_view name
) noexcept
{
    const auto found = std::find_if(operations.begin(), operations.end(), [name](const auto& operation) {
        return operation.name == name;
    });
    if (found == operations.end()) {
        return nullptr;
    }
    return &*found;
}
bool operator==(const PluginDefinition& left, const PluginDefinition& right) noexcept
{
    return std::tie(left.release, left.displayName, left.operations, left.limits) ==
           std::tie(right.release, right.displayName, right.operations, right.limits);
}
bool operator!=(const PluginDefinition& left, const PluginDefinition& right) noexcept
{
    return !(left == right);
}
bool operator==(const PluginAdvertisement& left, const PluginAdvertisement& right) noexcept
{
    return left.definition == right.definition && left.capabilities == right.capabilities;
}
bool operator==(const PluginInstanceAdvertisement& left, const PluginInstanceAdvertisement& right) noexcept
{
    return std::tie(left.instanceId, left.rpcEndpoint, left.instanceName, left.advertisement) ==
           std::tie(right.instanceId, right.rpcEndpoint, right.instanceName, right.advertisement);
}
bool operator!=(const PluginInstanceAdvertisement& left, const PluginInstanceAdvertisement& right) noexcept
{
    return !(left == right);
}
std::optional<std::string> PluginDefinition::Validate() const
{
    if (auto error = ValidatePluginRelease(release)) {
        return error;
    }
    if (displayName.empty() || displayName.size() > 512 ||
        std::any_of(displayName.begin(), displayName.end(), [](unsigned char c) { return c < 32 || c == 127; })) {
        return "display_name 为空、过长或含控制字符";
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
    if (limits.maxRunning == 0 || (limits.maxQueued != 0 && limits.maxQueuedBytes == 0) || limits.maxInputBytes == 0 ||
        limits.maxResultBytes == 0) {
        return "资源上限的运行数、排队字节或输入/输出预算非法";
    }
    return std::nullopt;
}

bool PluginDefinition::Matches(const PluginSelection& selection) const noexcept
{
    if (release != selection.release) {
        return false;
    }
    const auto* operation = FindPluginOperation(operations, selection.operation);
    return operation && operation->input == selection.input;
}

PluginCapabilityMatch PluginDefinition::CheckCapabilities(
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
    if (auto failure = CheckOperationCapability(enabled, selection.operation, inputBytes, resultBytes)) {
        return *failure;
    }
    return operation;
}

bool PluginDefinition::Supports(
    const PluginCapabilities& capabilities, const PluginSelection& selection, std::size_t inputBytes,
    std::size_t resultBytes
) const noexcept
{
    return std::holds_alternative<const PluginOperation*>(
        CheckCapabilities(capabilities.enabledOperations, selection, inputBytes, resultBytes)
    );
}

bool PluginDefinition::HasSameDefinition(const PluginDefinition& other) const noexcept
{
    return release == other.release && operations == other.operations;
}

std::optional<std::string> PluginAdvertisement::Validate() const
{
    if (auto error = definition.Validate()) {
        return error;
    }
    if (capabilities.maxLiveSessions == 0 || capabilities.enabledOperations.empty() ||
        capabilities.enabledOperations.size() > definition.operations.size()) {
        return "实例启用操作或逻辑会话容量非法";
    }
    std::set<std::string_view> names;
    for (const auto& capability : capabilities.enabledOperations) {
        if (!FindPluginOperation(definition.operations, capability.operation) ||
            !names.insert(capability.operation).second || capability.maxInputBytes == 0 ||
            capability.maxResultBytes == 0 || capability.maxInputBytes > definition.limits.maxInputBytes ||
            capability.maxResultBytes > definition.limits.maxResultBytes) {
            return "启用操作重复、不属于发布或字节预算越界：" + capability.operation;
        }
    }
    return std::nullopt;
}

bool PluginAdvertisement::Supports(const PluginSelection& selection, std::size_t inputBytes, std::size_t resultBytes)
    const noexcept
{
    return std::holds_alternative<const PluginOperation*>(
        definition.CheckCapabilities(capabilities.enabledOperations, selection, inputBytes, resultBytes)
    );
}

bool PluginAdvertisement::AllowsOperation(std::string_view name, std::size_t inputBytes, std::size_t resultBytes)
    const noexcept
{
    return !CheckOperationCapability(capabilities.enabledOperations, name, inputBytes, resultBytes);
}

}  // namespace dcp
