#include "PluginContract.h"

#include <algorithm>
#include <set>
#include <utility>

#include "PluginVersion.h"

namespace dcp {
PluginOperation::PluginOperation(std::string name, PayloadEncoding inputEncoding, PayloadEncoding outputEncoding)
    : PluginOperation(std::move(name), inputEncoding, outputEncoding, {outputEncoding})
{
}
PluginOperation::PluginOperation(
    std::string name, PayloadEncoding inputEncoding, PayloadEncoding outputEncoding,
    std::vector<PayloadEncoding> outputEncodings
)
    : name(std::move(name))
    , inputEncoding(inputEncoding)
    , outputEncoding(outputEncoding)
    , outputEncodings(std::move(outputEncodings))
{
    std::ranges::sort(this->outputEncodings);
}
std::optional<PayloadEncoding> ResolveOutputEncoding(
    const PluginOperation& operation, PayloadEncoding requested
) noexcept
{
    const auto selected = requested == PayloadEncoding::kUnspecified ? operation.outputEncoding : requested;
    if (std::ranges::find(operation.outputEncodings, selected) == operation.outputEncodings.end()) {
        return std::nullopt;
    }
    return selected;
}
std::optional<std::string> ValidatePayloadEncoding(PayloadEncoding encoding)
{
    if (encoding != PayloadEncoding::kJson && encoding != PayloadEncoding::kProtobuf &&
        encoding != PayloadEncoding::kBinary && encoding != PayloadEncoding::kCbor) {
        return "编码必须明确指定为 JSON、Protobuf、Binary 或 CBOR";
    }
    return std::nullopt;
}
std::string_view PayloadEncodingName(PayloadEncoding encoding) noexcept
{
    switch (encoding) {
        case PayloadEncoding::kJson:
            return "json";
        case PayloadEncoding::kProtobuf:
            return "protobuf";
        case PayloadEncoding::kBinary:
            return "binary";
        case PayloadEncoding::kCbor:
            return "cbor";
        case PayloadEncoding::kUnspecified:
            break;
    }
    return {};
}
std::optional<std::string> MakeModelPluginId(std::string_view functionType, std::string_view modelId)
{
    if (functionType.empty() || functionType.size() > kMaxModelFunctionTypeBytes || modelId.empty() ||
        modelId.size() > kMaxModelIdBytes ||
        !std::ranges::all_of(modelId, [](char digit) { return digit >= '0' && digit <= '9'; })) {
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
    if (operation.outputEncodings.empty() || operation.outputEncodings.size() > 4 ||
        !std::ranges::is_sorted(operation.outputEncodings) ||
        std::ranges::adjacent_find(operation.outputEncodings) != operation.outputEncodings.end()) {
        return "操作输出能力必须为非空、去重且按枚举顺序排列的编码集合";
    }
    for (const auto encoding : operation.outputEncodings) {
        if (ValidatePayloadEncoding(encoding)) {
            return "操作输出能力包含未知编码";
        }
    }
    if (!ResolveOutputEncoding(operation)) {
        return "默认输出编码必须属于操作支持集合";
    }
    return std::nullopt;
}
}  // namespace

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
    const auto found = std::ranges::find(operations, name, &PluginOperation::name);
    if (found == operations.end()) {
        return nullptr;
    }
    return &*found;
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
bool IsValidModelFunctionType(std::string_view type)
{
    return !type.empty() && type.size() <= kMaxModelFunctionTypeBytes && type.front() >= 'a' && type.front() <= 'z' &&
           std::ranges::all_of(type, [](char character) {
               return (character >= 'a' && character <= 'z') || (character >= '0' && character <= '9') ||
                      character == '.' || character == '_' || character == '-';
           });
}

bool MatchesPluginSelection(const PluginContract& contract, const PluginSelection& selection) noexcept
{
    return contract.release == selection.release &&
           FindPluginOperation(contract.operations, selection.operation) != nullptr;
}
std::optional<std::string> PluginPublishedLimits::Validate() const
{
    if (maxActiveExecutions == 0 || (maxQueuedTasks != 0 && maxQueuedInputBytes == 0) || maxInputBytes == 0 ||
        maxResultBytes == 0) {
        return "发布部署上限的活动数、排队字节或输入/输出预算非法";
    }
    return std::nullopt;
}
}  // namespace dcp
