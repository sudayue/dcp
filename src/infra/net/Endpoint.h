/**
 * @file Endpoint.h
 * @brief 进程间固定 endpoint 解析与校验
 */

#ifndef DCP_INFRA_NET_ENDPOINT_H
#define DCP_INFRA_NET_ENDPOINT_H

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace dcp::net {

struct Endpoint
{
    std::string host;
    std::uint16_t port = 0;
};

/** @throws std::runtime_error endpoint 不是合法的 host:port 或包含 NUL 字符 */
Endpoint ParseEndpoint(std::string_view field, std::string_view value);

bool IsWildcard(std::string_view host) noexcept;
bool IsLoopback(std::string_view host) noexcept;

/** @throws std::runtime_error endpoint 为空、使用通配地址或不满足 loopback 约束 */
Endpoint RequireFixed(
    std::string_view field, std::string_view value, bool allowWildcard = false, bool requireLoopback = false
);

/**
 * @brief 校验插件/Worker 发布端点（host:port）
 *
 * host 支持非通配 IPv4、带括号 IPv6 与 DNS 主机名；端口 1~65535，拒绝嵌入的 NUL 字符。
 * 相较 ParseEndpoint，进一步校验主机格式并拒绝通配地址。
 */
bool IsValidAdvertisedEndpoint(const std::string& endpoint);

/**
 * @brief 判断发布端点主机是否被白名单放行
 *
 * 环回地址恒放行；白名单为空视为不限制；规则支持精确匹配、IPv4 CIDR
 * （a.b.c.d/prefix）与 DNS 后缀（".example.com"）。
 */
bool IsAdvertisedEndpointAllowed(const std::string& endpoint, const std::vector<std::string>& allowedHosts);

}  // namespace dcp::net

#endif  // DCP_INFRA_NET_ENDPOINT_H
