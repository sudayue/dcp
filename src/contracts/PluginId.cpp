#include "PluginId.h"

#include <algorithm>
#include <stdexcept>
#include <utility>

#include "ValueFormat.h"

namespace dcp {
PluginId::PluginId(std::string value)
    : m_value(std::move(value))
{
    if (!IsValidIdentifier(m_value)) {
        throw std::invalid_argument("逻辑插件标识必须为规范小写标识");
    }
}

std::optional<PluginId> PluginId::Parse(std::string_view value)
{
    if (!IsValidIdentifier(value)) {
        return std::nullopt;
    }
    return PluginId(std::string(value));
}

std::optional<PluginId> MakeModelPluginId(std::string_view functionType, std::string_view modelId)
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
    return PluginId::Parse("model." + type + "." + std::string(modelId.substr(firstDigit)));
}
}  // namespace dcp
