/**
 * @file ProtocolValidation.h
 * @brief 公共协议字段校验接口
 */

#ifndef DCP_COMMON_PROTOCOL_PROTOCOL_VALIDATION_H
#define DCP_COMMON_PROTOCOL_PROTOCOL_VALIDATION_H

#include <cstdint>
#include <string_view>

namespace dcp {

/**
 * @brief 校验逻辑能力路由键
 * @param routeKey 待校验的路由键
 * @return 满足公共协议约束时返回 true
 */
bool IsValidRouteKey(std::string_view routeKey);

/**
 * @brief 校验进程 ID
 * @param processId 待校验的进程 ID
 * @return 正数时返回 true
 */
bool IsValidProcessId(std::int64_t processId);

}  // namespace dcp

#endif  // DCP_COMMON_PROTOCOL_PROTOCOL_VALIDATION_H
