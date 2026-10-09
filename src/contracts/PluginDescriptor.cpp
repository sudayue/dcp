
#include "PluginDescriptor.h"

#include <algorithm>
#include <limits>
#include <set>
#include <tuple>

namespace dcp {
namespace {

bool IsValidText(std::string_view value, std::size_t maxBytes) noexcept
{
    if (value.empty() || value.size() > maxBytes) {
        return false;
    }
    return std::none_of(value.begin(), value.end(), [](unsigned char character) {
        return character < 32 || character == 127;
    });
}

bool IsValidSchema(const PayloadSchema& schema) noexcept
{
    const bool knownEncoding = schema.encoding == execution_contract::PayloadEncoding::kJson ||
                               schema.encoding == execution_contract::PayloadEncoding::kProtobuf;
    return IsValidPluginId(schema.id) && schema.version != 0 && knownEncoding;
}

bool MatchesCapabilities(
    const PluginDescriptor& definition, const std::vector<PluginOperationCapability>& enabled,
    const PluginSelection& selection, std::size_t inputBytes, std::size_t maxResultBytes
) noexcept
{
    if (!MatchesPlugin(definition, selection)) {
        return false;
    }
    return std::any_of(enabled.begin(), enabled.end(), [&](const auto& capability) {
        return capability.operation == selection.operation && inputBytes <= capability.maxInputBytes &&
               maxResultBytes > 0 && maxResultBytes <= capability.maxResultBytes;
    });
}

}  // namespace

bool operator==(const PayloadSchema& left, const PayloadSchema& right) noexcept
{
    return std::tie(left.id, left.version, left.encoding) == std::tie(right.id, right.version, right.encoding);
}

bool operator!=(const PayloadSchema& left, const PayloadSchema& right) noexcept
{
    return !(left == right);
}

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

bool operator==(const PluginDescriptor& left, const PluginDescriptor& right) noexcept
{
    return std::tie(
               left.pluginId, left.displayName, left.source, left.adapter, left.version, left.packageDigest,
               left.operations, left.limits
           ) ==
           std::tie(
               right.pluginId, right.displayName, right.source, right.adapter, right.version, right.packageDigest,
               right.operations, right.limits
           );
}

bool operator!=(const PluginDescriptor& left, const PluginDescriptor& right) noexcept
{
    return !(left == right);
}

bool IsValidPluginId(std::string_view value) noexcept
{
    if (value.empty() || value.size() > 128 || value.front() < 'a' || value.front() > 'z') {
        return false;
    }
    return std::all_of(value.begin(), value.end(), [](char character) {
        return (character >= 'a' && character <= 'z') || (character >= '0' && character <= '9') || character == '.' ||
               character == '_' || character == '-';
    });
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

bool IsValidPackageDigest(std::string_view value) noexcept
{
    return value.size() == 64 && std::all_of(value.begin(), value.end(), [](char character) {
               return (character >= '0' && character <= '9') || (character >= 'a' && character <= 'f');
           });
}

std::string_view PluginSourceName(PluginSource source) noexcept
{
    switch (source) {
        case PluginSource::kBuiltin:
            return "builtin";
        case PluginSource::kExternal:
            return "external";
    }
    return {};
}

std::optional<std::string> ValidatePluginDescriptor(const PluginDescriptor& descriptor)
{
    if (!IsValidPluginId(descriptor.pluginId) || !IsValidText(descriptor.displayName, 512)) {
        return "插件标识或展示名非法";
    }
    if (!IsValidPluginVersion(descriptor.version) || !IsValidPackageDigest(descriptor.packageDigest)) {
        return "插件版本或 SHA-256 包摘要非法";
    }
    if (PluginSourceName(descriptor.source).empty() ||
        (descriptor.source == PluginSource::kBuiltin && !descriptor.adapter.empty()) ||
        (descriptor.source == PluginSource::kExternal && !IsValidPluginId(descriptor.adapter))) {
        return "插件来源或适配器声明非法";
    }
    if (descriptor.operations.empty() || descriptor.operations.size() > 64) {
        return "插件必须声明 1～64 个操作";
    }
    std::set<std::string_view> names;
    for (const auto& operation : descriptor.operations) {
        if (!IsValidPluginId(operation.name) || !IsValidSchema(operation.input) || !IsValidSchema(operation.output) ||
            !names.insert(operation.name).second ||
            (operation.kind != PluginOperationKind::kCompute && operation.kind != PluginOperationKind::kWorkflow) ||
            (operation.visibility != PluginOperationVisibility::kPublic &&
             operation.visibility != PluginOperationVisibility::kInternal)) {
            return "插件操作或输入输出 schema 非法、重复";
        }
    }
    const auto& limits = descriptor.limits;
    constexpr auto kMaxProtocolBytes = static_cast<std::size_t>(std::numeric_limits<int>::max());
    if (limits.maxRunning == 0 || limits.maxRunning > std::numeric_limits<std::uint32_t>::max() ||
        limits.maxQueued > std::numeric_limits<std::uint32_t>::max() ||
        (limits.maxQueued != 0 && limits.maxQueuedBytes == 0) || limits.maxInputBytes == 0 ||
        limits.maxInputBytes > kMaxProtocolBytes || limits.maxResultBytes == 0 ||
        limits.maxResultBytes > kMaxProtocolBytes) {
        return "插件数量或字节容量非法";
    }
    return std::nullopt;
}

const PluginOperation* FindPluginOperation(const PluginDescriptor& descriptor, std::string_view operation) noexcept
{
    const auto found =
        std::find_if(descriptor.operations.begin(), descriptor.operations.end(), [operation](const auto& candidate) {
            return candidate.name == operation;
        });
    if (found == descriptor.operations.end()) {
        return nullptr;
    }
    return &*found;
}

bool IsSamePluginDefinition(const PluginDescriptor& left, const PluginDescriptor& right) noexcept
{
    return std::tie(left.pluginId, left.source, left.adapter, left.version, left.packageDigest, left.operations) ==
           std::tie(right.pluginId, right.source, right.adapter, right.version, right.packageDigest, right.operations);
}

bool MatchesPlugin(const PluginDescriptor& descriptor, const PluginSelection& selection) noexcept
{
    if (descriptor.pluginId != selection.pluginId || descriptor.version != selection.version ||
        descriptor.packageDigest != selection.packageDigest) {
        return false;
    }
    const auto* operation = FindPluginOperation(descriptor, selection.operation);
    return operation != nullptr && operation->input == selection.input;
}

std::optional<std::string> ValidatePluginAdvertisement(const PluginAdvertisement& advertisement)
{
    if (const auto error = ValidatePluginDescriptor(advertisement.definition)) {
        return error;
    }
    if (advertisement.maxLiveSessions == 0 ||
        advertisement.maxLiveSessions > std::numeric_limits<std::uint32_t>::max() ||
        advertisement.enabledOperations.empty() ||
        advertisement.enabledOperations.size() > advertisement.definition.operations.size()) {
        return "实例启用操作或逻辑会话容量非法";
    }
    std::set<std::string_view> names;
    for (const auto& capability : advertisement.enabledOperations) {
        if (!FindPluginOperation(advertisement.definition, capability.operation) ||
            !names.insert(capability.operation).second || capability.maxInputBytes == 0 ||
            capability.maxResultBytes == 0 ||
            capability.maxInputBytes > advertisement.definition.limits.maxInputBytes ||
            capability.maxResultBytes > advertisement.definition.limits.maxResultBytes) {
            return "实例启用操作不是发布子集、重复或字节预算非法";
        }
    }
    return std::nullopt;
}

bool operator==(const PluginOperationCapability& left, const PluginOperationCapability& right) noexcept
{
    return left.operation == right.operation && left.maxInputBytes == right.maxInputBytes &&
           left.maxResultBytes == right.maxResultBytes;
}

bool operator==(const PluginInstancePolicy& left, const PluginInstancePolicy& right) noexcept
{
    return left.maxLiveSessions == right.maxLiveSessions && left.enabledOperations == right.enabledOperations;
}

bool operator==(const PluginAdvertisement& left, const PluginAdvertisement& right) noexcept
{
    return left.definition == right.definition && left.maxLiveSessions == right.maxLiveSessions &&
           left.enabledOperations == right.enabledOperations;
}

bool operator==(const PluginInstanceAdvertisement& left, const PluginInstanceAdvertisement& right) noexcept
{
    return left.instanceId == right.instanceId && left.rpcEndpoint == right.rpcEndpoint &&
           left.instanceName == right.instanceName && left.advertisement == right.advertisement;
}

bool operator!=(const PluginInstanceAdvertisement& left, const PluginInstanceAdvertisement& right) noexcept
{
    return !(left == right);
}

bool operator==(const PluginSelection& left, const PluginSelection& right) noexcept
{
    return left.pluginId == right.pluginId && left.version == right.version &&
           left.packageDigest == right.packageDigest && left.operation == right.operation && left.input == right.input;
}

bool operator!=(const PluginSelection& left, const PluginSelection& right) noexcept
{
    return !(left == right);
}

PluginAdvertisement MakePluginAdvertisement(
    PluginDescriptor definition, const std::optional<PluginInstancePolicy>& policy
)
{
    PluginAdvertisement result;
    if (policy) {
        result.enabledOperations = policy->enabledOperations;
        result.maxLiveSessions = policy->maxLiveSessions;
    } else {
        result.maxLiveSessions = definition.limits.maxRunning + definition.limits.maxQueued;
        for (const auto& operation : definition.operations) {
            result.enabledOperations.push_back(
                {operation.name, definition.limits.maxInputBytes, definition.limits.maxResultBytes}
            );
        }
    }
    result.definition = std::move(definition);
    return result;
}

bool MatchesPluginAdvertisement(
    const PluginAdvertisement& advertisement, const PluginSelection& selection, std::size_t inputBytes,
    std::size_t maxResultBytes
) noexcept
{
    return MatchesCapabilities(
        advertisement.definition, advertisement.enabledOperations, selection, inputBytes, maxResultBytes
    );
}

bool MatchesPluginAdvertisement(
    const PluginDescriptor& definition, const PluginInstancePolicy& policy, const PluginSelection& selection,
    std::size_t inputBytes, std::size_t maxResultBytes
) noexcept
{
    return MatchesCapabilities(definition, policy.enabledOperations, selection, inputBytes, maxResultBytes);
}

}  // namespace dcp
