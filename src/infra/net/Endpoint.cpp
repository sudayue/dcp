/**
 * @file Endpoint.cpp
 * @brief 进程间固定 endpoint 解析与校验实现
 */

#include "Endpoint.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include <arpa/inet.h>
#include <netinet/in.h>

namespace dcp::net {

Endpoint ParseEndpoint(std::string_view field, std::string_view value)
{
    const std::size_t separator = value.rfind(':');
    if (separator == std::string_view::npos || separator == 0 || separator + 1 >= value.size()) {
        throw std::runtime_error(std::string(field) + " 必须使用固定的 host:port");
    }

    const std::string_view host = value.substr(0, separator);
    if (std::any_of(host.begin(), host.end(), [](char character) {
            return character == '\0' || std::isspace(static_cast<unsigned char>(character)) != 0;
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

// ===== 发布端点校验（自 Worker 插件注册适配器收敛，供注册/心跳共用） =====

namespace {

bool IsValidDnsHostname(const std::string& host)
{
    if (host.empty() || host.size() > 253) {
        return false;
    }
    std::size_t labelStart = 0;
    bool allNumeric = true;
    for (std::size_t i = 0; i <= host.size(); ++i) {
        if (i == host.size() || host[i] == '.') {
            const std::size_t labelLength = i - labelStart;
            if (labelLength == 0 || labelLength > 63 || host[labelStart] == '-' || host[i - 1] == '-') {
                return false;
            }
            labelStart = i + 1;
        } else if (std::isalnum(static_cast<unsigned char>(host[i])) != 0 || host[i] == '-') {
            if (std::isdigit(static_cast<unsigned char>(host[i])) == 0) {
                allNumeric = false;
            }
        } else {
            return false;
        }
    }
    return !allNumeric;
}

bool IsValidAdvertisedHost(const std::string& host)
{
    if (host.empty() || host.find('\0') != std::string::npos) {
        return false;
    }
    if (host.front() == '[' && host.back() == ']') {
        const std::string inner = host.substr(1, host.size() - 2);
        struct in6_addr address6
        {
        };
        if (inet_pton(AF_INET6, inner.c_str(), &address6) != 1) {
            return false;
        }
        return IN6_IS_ADDR_UNSPECIFIED(&address6) == 0;
    }
    struct in_addr address4
    {
    };
    if (inet_pton(AF_INET, host.c_str(), &address4) == 1) {
        return address4.s_addr != INADDR_ANY;
    }
    return IsValidDnsHostname(host);
}

std::optional<int> ExtractAdvertisedPort(const std::string& endpoint)
{
    std::string host;
    std::string_view portStr;
    if (!endpoint.empty() && endpoint.front() == '[') {
        const auto closeBracket = endpoint.find(']');
        if (closeBracket == std::string::npos) {
            return std::nullopt;
        }
        host = endpoint.substr(0, closeBracket + 1);
        if (closeBracket + 1 >= endpoint.size() || endpoint[closeBracket + 1] != ':') {
            return std::nullopt;
        }
        portStr = std::string_view(endpoint).substr(closeBracket + 2);
    } else {
        const auto lastColon = endpoint.rfind(':');
        if (lastColon == std::string::npos || lastColon == 0) {
            return std::nullopt;
        }
        host = endpoint.substr(0, lastColon);
        portStr = std::string_view(endpoint).substr(lastColon + 1);
    }
    if (portStr.empty() || !IsValidAdvertisedHost(host)) {
        return std::nullopt;
    }
    int port = 0;
    const auto [ptr, ec] = std::from_chars(portStr.data(), portStr.data() + portStr.size(), port);
    if (ec != std::errc{} || ptr != portStr.data() + portStr.size() || port < 1 || port > 65535) {
        return std::nullopt;
    }
    return port;
}

bool MatchesIpv4Cidr(const std::string& host, const std::string& rule)
{
    const auto slashPosition = rule.find('/');
    if (slashPosition == std::string::npos) {
        return false;
    }
    const std::string network = rule.substr(0, slashPosition);
    const auto prefixStr = std::string_view(rule).substr(slashPosition + 1);
    int prefixLength = 0;
    const auto [ptr, ec] = std::from_chars(prefixStr.data(), prefixStr.data() + prefixStr.size(), prefixLength);
    if (ec != std::errc{} || ptr != prefixStr.data() + prefixStr.size() || prefixLength < 0 || prefixLength > 32) {
        return false;
    }
    struct in_addr hostAddress
    {
    };
    struct in_addr networkAddress
    {
    };
    if (inet_pton(AF_INET, host.c_str(), &hostAddress) != 1 ||
        inet_pton(AF_INET, network.c_str(), &networkAddress) != 1) {
        return false;
    }
    const uint32_t mask = prefixLength == 0 ? 0 : htonl(~((1u << (32 - prefixLength)) - 1));
    return (hostAddress.s_addr & mask) == (networkAddress.s_addr & mask);
}

}  // namespace

bool IsValidAdvertisedEndpoint(const std::string& endpoint)
{
    return ExtractAdvertisedPort(endpoint).has_value();
}

bool IsAdvertisedEndpointAllowed(const std::string& endpoint, const std::vector<std::string>& allowedHosts)
{
    std::string host;
    if (!endpoint.empty() && endpoint.front() == '[') {
        const auto closeBracket = endpoint.find(']');
        if (closeBracket == std::string::npos) {
            return false;
        }
        host = endpoint.substr(1, closeBracket - 1);
    } else {
        const auto lastColon = endpoint.rfind(':');
        host = lastColon == std::string::npos ? endpoint : endpoint.substr(0, lastColon);
    }

    if (host == "0.0.0.0" || host == "::") {
        return false;
    }
    if (host == "127.0.0.1" || host == "localhost" || host == "::1") {
        return true;
    }
    if (allowedHosts.empty()) {
        return true;
    }
    for (const auto& rule : allowedHosts) {
        if (host == rule) {
            return true;
        }
        if (rule.find('/') != std::string::npos && MatchesIpv4Cidr(host, rule)) {
            return true;
        }
        if (!rule.empty() && rule.front() == '.' && host.size() > rule.size() &&
            host.compare(host.size() - rule.size(), rule.size(), rule) == 0) {
            return true;
        }
    }
    return false;
}

}  // namespace dcp::net
