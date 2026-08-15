/**
 * @file PluginIdentity.cpp
 * @brief 跨进程共享的 Plugin 逻辑身份与派生键实现
 */

#include "PluginIdentity.h"

#include <stdexcept>
#include <tuple>

namespace dcp {
namespace {

/** @brief 判断字符是否为小写 ASCII 字母或数字 */
bool IsLowerAsciiOrDigit(char character) noexcept
{
    return (character >= 'a' && character <= 'z') || (character >= '0' && character <= '9');
}

}  // namespace

bool operator==(const PluginKey& left, const PluginKey& right) noexcept
{
    return left.type == right.type && left.subtype == right.subtype && left.id == right.id;
}

bool operator!=(const PluginKey& left, const PluginKey& right) noexcept
{
    return !(left == right);
}

bool operator<(const PluginKey& left, const PluginKey& right) noexcept
{
    return std::tie(left.type, left.subtype, left.id) < std::tie(right.type, right.subtype, right.id);
}

bool IsValidPluginSubtype(std::string_view subtype) noexcept
{
    if (subtype.empty()) {
        return true;
    }
    if (subtype.size() > 64 || !IsLowerAsciiOrDigit(subtype.front())) {
        return false;
    }
    for (const char character : subtype) {
        if (!IsLowerAsciiOrDigit(character) && character != '_' && character != '-') {
            return false;
        }
    }
    return true;
}

bool IsValidPluginKey(const PluginKey& key) noexcept
{
    const bool knownType = key.type == PluginType::kModel || key.type == PluginType::kHost;
    return knownType && key.id > 0 && IsValidPluginSubtype(key.subtype);
}

std::string_view PluginTypeName(PluginType type) noexcept
{
    switch (type) {
        case PluginType::kModel:
            return "model";
        case PluginType::kHost:
            return "host";
    }
    return "";
}

std::optional<PluginType> ParsePluginType(std::string_view value) noexcept
{
    if (value == "model") {
        return PluginType::kModel;
    }
    if (value == "host") {
        return PluginType::kHost;
    }
    return std::nullopt;
}

std::string MakeRouteKey(const PluginKey& key)
{
    if (!IsValidPluginKey(key)) {
        throw std::invalid_argument("PluginKey 非法，无法生成 route_key");
    }

    std::string routeKey(PluginTypeName(key.type));
    routeKey.push_back('/');
    if (!key.subtype.empty()) {
        routeKey.append(key.subtype);
        routeKey.push_back('/');
    }
    routeKey.append(std::to_string(key.id));
    return routeKey;
}

std::filesystem::path MakePluginRelativePath(const PluginKey& key)
{
    if (!IsValidPluginKey(key)) {
        throw std::invalid_argument("PluginKey 非法，无法生成安装路径");
    }

    std::filesystem::path path = std::filesystem::path("plugins") / PluginTypeName(key.type);
    if (!key.subtype.empty()) {
        path /= key.subtype;
    }
    path /= std::to_string(key.id);
    return path;
}

}  // namespace dcp
