/**
 * @file Endpoint.cpp
 * @brief 进程间固定 endpoint 解析与校验实现
 */

#include "Net/Endpoint.h"

#include <algorithm>
#include <charconv>
#include <cctype>
#include <stdexcept>
#include <string>
#include <system_error>

namespace dcp::net {

Endpoint ParseEndpoint(std::string_view field, std::string_view value)
{
    const std::size_t separator = value.rfind(':');
    if (separator == std::string_view::npos || separator == 0 || separator + 1 >= value.size()) {
        throw std::runtime_error(std::string(field) + " 必须使用固定的 host:port");
    }

    const std::string_view host = value.substr(0, separator);
    if (std::any_of(host.begin(), host.end(), [](char character) {
            return std::isspace(static_cast<unsigned char>(character)) != 0;
        })) {
        throw std::runtime_error(std::string(field) + " 的 host 无效");
    }

    int port = 0;
    const char* begin = value.data() + separator + 1;
    const char* end = value.data() + value.size();
    const auto parsed = std::from_chars(begin, end, port);
    if (parsed.ec != std::errc{} || parsed.ptr != end || port <= 0 || port > 65535) {
        throw std::runtime_error(std::string(field) + " 必须使用固定的 1..65535 端口");
    }

    return Endpoint{std::string(host), static_cast<std::uint16_t>(port)};
}

bool IsWildcard(std::string_view host) noexcept
{
    return host == "*" || host == "0.0.0.0" || host == "::" || host == "[::]";
}

bool IsLoopback(std::string_view host) noexcept
{
    return host == "127.0.0.1" || host == "localhost" || host == "::1" || host == "[::1]";
}

Endpoint RequireFixed(std::string_view field, std::string_view value, bool allowWildcard, bool requireLoopback)
{
    if (value.empty()) {
        throw std::runtime_error(std::string(field) + " 不能为空");
    }
    Endpoint endpoint = ParseEndpoint(field, value);
    if (!allowWildcard && IsWildcard(endpoint.host)) {
        throw std::runtime_error(std::string(field) + " 必须使用可连接的固定主机地址");
    }
    if (requireLoopback && !IsLoopback(endpoint.host)) {
        throw std::runtime_error(std::string(field) + " 必须使用 loopback 主机地址");
    }
    return endpoint;
}

}  // namespace dcp::net
