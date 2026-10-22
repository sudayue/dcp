#include "PluginContract.h"

#include <algorithm>
#include <set>
#include <tuple>

#include "PluginVersion.h"

namespace dcp {
std::optional<std::string> ValidatePayloadEncoding(PayloadEncoding encoding)
{
    if (encoding != PayloadEncoding::kJson && encoding != PayloadEncoding::kProtobuf &&
        encoding != PayloadEncoding::kBinary) {
        return "编码必须明确指定为 JSON、Protobuf 或 Binary";
    }
    return std::nullopt;
}
std::optional<std::string> MakeModelPluginId(std::string_view functionType, std::string_view modelId)
{
    if (functionType.empty() || functionType.size() > kMaxModelFunctionTypeBytes || modelId.empty() ||
        modelId.size() > kMaxModelIdBytes ||
        !std::all_of(modelId.begin(), modelId.end(), [](char digit) { return digit >= '0' && digit <= '9'; })) {
        return std::nullopt;
    }
    const auto firstDigit = modelId.find_first_not_of('0');
    if (firstDigit == std::string_view::npos) {
        return std::nullopt;
    }
    const auto normalizedId = modelId.substr(firstDigit);
    const std::string_view prefix = "model.";
    const auto identitySize = prefix.size() + functionType.size() + 1 + normalizedId.size();
    if (identitySize > kMaxPluginIdBytes) {
        return std::nullopt;
    }
    std::string identity;
    identity.reserve(identitySize);
    identity.append(prefix);
    const auto typeBegin = identity.size();
    identity.append(functionType);
    const auto typeEnd = identity.size();
    for (auto index = typeBegin; index < typeEnd; ++index) {
        auto& character = identity[index];
        if (character >= 'A' && character <= 'Z') {
            character = static_cast<char>(character - 'A' + 'a');
        }
    }
    identity.push_back('.');
    identity.append(normalizedId);
    return identity;
}
namespace {
std::optional<std::string> ValidatePluginOperation(const PluginOperation& operation)
{
    if (operation.name.empty() || operation.name.size() > kMaxPluginOperationNameBytes) {
        return "operation.name 必须为 1～128 字节的非空名称";
    }
    if (auto error = ValidatePayloadEncoding(operation.inputEncoding)) {
        return "operation " + operation.name + " 输入：" + *error;
    }
    if (auto error = ValidatePayloadEncoding(operation.outputEncoding)) {
        return "operation " + operation.name + " 输出：" + *error;
    }
    return std::nullopt;
}
}  // namespace
bool operator==(const PluginOperation& left, const PluginOperation& right) noexcept
{
    return left.name == right.name && left.inputEncoding == right.inputEncoding &&
           left.outputEncoding == right.outputEncoding;
}

bool operator==(const PluginOperationRef& left, const PluginOperationRef& right) noexcept
{
    return left.pluginId == right.pluginId && left.operation == right.operation;
}
bool operator==(const PluginRelease& left, const PluginRelease& right) noexcept
{
    return std::tie(left.pluginId, left.version) == std::tie(right.pluginId, right.version);
}
bool operator!=(const PluginRelease& left, const PluginRelease& right) noexcept
{
    return !(left == right);
}

bool operator==(const PluginSelection& left, const PluginSelection& right) noexcept
{
    return left.release == right.release && left.operation == right.operation;
}
bool operator!=(const PluginSelection& left, const PluginSelection& right) noexcept
{
    return !(left == right);
}
std::optional<std::string> ValidatePluginRelease(const PluginRelease& release)
{
    if (release.pluginId.empty() || release.pluginId.size() > kMaxPluginIdBytes) {
        return "plugin_id 必须为 1～128 字节的非空身份";
    }
    if (!IsValidPluginVersion(release.version)) {
        return "version 必须为合法语义版本，核心版本可省略次版本和修订号";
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
bool operator==(const PluginContract& left, const PluginContract& right) noexcept
{
    return left.release == right.release && left.operations == right.operations;
}
bool operator!=(const PluginContract& left, const PluginContract& right) noexcept
{
    return !(left == right);
}
std::optional<std::string> PluginContract::Validate() const
{
    if (auto error = ValidatePluginRelease(release)) {
        return error;
    }
    if (operations.empty() || operations.size() > kMaxPluginOperationCount) {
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
    return std::nullopt;
}
bool PluginContract::Matches(const PluginSelection& selection) const noexcept
{
    return release == selection.release && FindPluginOperation(operations, selection.operation) != nullptr;
}
}  // namespace dcp
