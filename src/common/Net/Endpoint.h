/**
 * @file Endpoint.h
 * @brief 进程间固定 endpoint 解析与校验
 */

#ifndef DCP_COMMON_NET_ENDPOINT_H
#define DCP_COMMON_NET_ENDPOINT_H

#include <cstdint>
#include <string>
#include <string_view>

namespace dcp::net {

struct Endpoint
{
    std::string host;
    std::uint16_t port = 0;
};

/** @throws std::runtime_error endpoint 不是合法的 host:port */
Endpoint ParseEndpoint(std::string_view field, std::string_view value);

bool IsWildcard(std::string_view host) noexcept;
bool IsLoopback(std::string_view host) noexcept;

/** @throws std::runtime_error endpoint 为空、使用通配地址或不满足 loopback 约束 */
Endpoint RequireFixed(std::string_view field, std::string_view value, bool allowWildcard = false,
                      bool requireLoopback = false);

}  // namespace dcp::net

#endif  // DCP_COMMON_NET_ENDPOINT_H
