#include "PluginContract.h"

#include <algorithm>
#include <tuple>

#include "ValueFormat.h"
namespace dcp {
namespace {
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

bool IsValidPluginId(std::string_view value) noexcept
{
    return IsValidIdentifier(value);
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
    return IsCanonicalSha256(value);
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
bool operator==(const PluginMetadata& left, const PluginMetadata& right) noexcept
{
    return std::tie(left.displayName, left.source, left.adapter) ==
           std::tie(right.displayName, right.source, right.adapter);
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
    if (!IsValidPluginId(release.pluginId)) {
        return "plugin_id 必须为 1～128 字节的小写标识";
    }
    if (!IsValidPluginVersion(release.version)) {
        return "version 必须为不含空白或路径的有限版本文本";
    }
    if (!IsValidPackageDigest(release.packageDigest)) {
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
}  // namespace dcp
