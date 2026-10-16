#include "PluginContract.h"

#include <algorithm>
#include <set>
#include <tuple>

#include "ValueFormat.h"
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
    if (functionType.empty() || functionType.size() > 128 || modelId.empty() || modelId.size() > 128 ||
        !std::all_of(modelId.begin(), modelId.end(), [](char digit) { return digit >= '0' && digit <= '9'; })) {
        return std::nullopt;
    }
    std::string type(functionType);
    for (char& character : type) {
        if (character >= 'A' && character <= 'Z') {
            character = static_cast<char>(character - 'A' + 'a');
        }
    }
    const auto firstDigit = modelId.find_first_not_of('0');
    if (!IsValidIdentifier(type) || firstDigit == std::string_view::npos) {
        return std::nullopt;
    }
    std::string identity = "model." + type + "." + std::string(modelId.substr(firstDigit));
    if (!IsValidIdentifier(identity)) {
        return std::nullopt;
    }
    return identity;
}
namespace {
/** 实际启用与字节预算由同一规则判断，发布/编码匹配仍由定义维护。 */
std::optional<PluginCapabilityFailure> CheckOperationCapability(
    const std::vector<PluginOperationCapability>& enabled, std::string_view name, std::size_t inputSize,
    std::size_t resultSize
) noexcept
{
    const auto capability =
        std::find_if(enabled.begin(), enabled.end(), [name](const auto& value) { return value.operation == name; });
    if (capability == enabled.end()) {
        return PluginCapabilityFailure::kOperationDisabled;
    }
    if (resultSize == 0 || inputSize > capability->maxInputSize || resultSize > capability->maxResultSize) {
        return PluginCapabilityFailure::kBudgetUnsupported;
    }
    return std::nullopt;
}
}  // namespace
bool operator==(const PluginOperation& left, const PluginOperation& right) noexcept
{
    return left.name == right.name && left.inputEncoding == right.inputEncoding &&
           left.outputEncoding == right.outputEncoding && left.kind == right.kind &&
           left.visibility == right.visibility;
}

bool operator==(const PluginCapacity& left, const PluginCapacity& right) noexcept
{
    return std::tie(left.maxRunning, left.maxQueued, left.maxQueuedSize, left.maxInputSize, left.maxResultSize) ==
           std::tie(right.maxRunning, right.maxQueued, right.maxQueuedSize, right.maxInputSize, right.maxResultSize);
}

bool operator==(const PluginOperationCapability& left, const PluginOperationCapability& right) noexcept
{
    return left.operation == right.operation && left.maxInputSize == right.maxInputSize &&
           left.maxResultSize == right.maxResultSize;
}

bool operator==(const PluginCapabilities& left, const PluginCapabilities& right) noexcept
{
    return left.maxLiveSessions == right.maxLiveSessions && left.enabledOperations == right.enabledOperations;
}
bool operator==(const PluginOperationRef& left, const PluginOperationRef& right) noexcept
{
    return left.pluginId == right.pluginId && left.operation == right.operation;
}
bool MatchesOperationRequest(const PluginOperationRequest& request, const PluginSelection& selection) noexcept
{
    if (const auto* exact = std::get_if<PluginSelection>(&request)) {
        return *exact == selection;
    }
    const auto& logical = std::get<PluginOperationRef>(request);
    return logical.pluginId == selection.release.pluginId && logical.operation == selection.operation;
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
    return left.release == right.release && left.operation == right.operation;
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
        return "version 必须为合法语义版本，核心版本可省略次版本和修订号";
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
    if (auto error = ValidatePayloadEncoding(operation.inputEncoding)) {
        return "operation " + operation.name + " 输入：" + *error;
    }
    if (auto error = ValidatePayloadEncoding(operation.outputEncoding)) {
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
    if (limits.maxRunning == 0 || (limits.maxQueued != 0 && limits.maxQueuedSize == 0) || limits.maxInputSize == 0 ||
        limits.maxResultSize == 0) {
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
    return operation != nullptr;
}

PluginCapabilityMatch PluginDefinition::CheckCapabilities(
    const std::vector<PluginOperationCapability>& enabled, const PluginSelection& selection, std::size_t inputSize,
    std::size_t resultSize
) const noexcept
{
    if (release != selection.release) {
        return PluginCapabilityFailure::kContractNotFound;
    }
    const auto* operation = FindPluginOperation(operations, selection.operation);
    if (!operation) {
        return PluginCapabilityFailure::kContractNotFound;
    }
    if (auto failure = CheckOperationCapability(enabled, selection.operation, inputSize, resultSize)) {
        return *failure;
    }
    return operation;
}

bool PluginDefinition::Supports(
    const PluginCapabilities& capabilities, const PluginSelection& selection, std::size_t inputSize,
    std::size_t resultSize
) const noexcept
{
    return std::holds_alternative<const PluginOperation*>(
        CheckCapabilities(capabilities.enabledOperations, selection, inputSize, resultSize)
    );
}

bool PluginDefinition::HasSameReleaseContract(const PluginDefinition& other) const noexcept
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
            !names.insert(capability.operation).second || capability.maxInputSize == 0 ||
            capability.maxResultSize == 0 || capability.maxInputSize > definition.limits.maxInputSize ||
            capability.maxResultSize > definition.limits.maxResultSize) {
            return "启用操作重复、不属于发布或字节预算越界：" + capability.operation;
        }
    }
    return std::nullopt;
}

bool PluginAdvertisement::Supports(const PluginSelection& selection, std::size_t inputSize, std::size_t resultSize)
    const noexcept
{
    return std::holds_alternative<const PluginOperation*>(
        definition.CheckCapabilities(capabilities.enabledOperations, selection, inputSize, resultSize)
    );
}

bool PluginAdvertisement::AllowsOperation(std::string_view name, std::size_t inputSize, std::size_t resultSize)
    const noexcept
{
    return !CheckOperationCapability(capabilities.enabledOperations, name, inputSize, resultSize);
}

}  // namespace dcp
