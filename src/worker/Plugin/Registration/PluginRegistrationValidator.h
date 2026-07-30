/**
 * @file Registration/PluginRegistrationValidator.h
 * @brief Plugin 注册请求静态字段校验(集中,v3.1 §9 R04-09)
 *
 * 从 PluginRegistrationService 抽出的注册字段校验:协议版本、身份、字段边界、route_key 与
 * plugin_id/type 一致性。PluginRegistrationService 只负责协议适配与协调,不内联逐项校验。
 */

#ifndef DCP_WORKER_PLUGIN_REGISTRATION_PLUGIN_REGISTRATION_VALIDATOR_H
#define DCP_WORKER_PLUGIN_REGISTRATION_PLUGIN_REGISTRATION_VALIDATOR_H

#include <optional>
#include <string>

#include "plugin_registration.pb.h"  // dcp::worker::v1::RegisterPluginRequest

namespace dcp {

/**
 * @brief 校验 Plugin 注册请求的协议版本、身份与字段边界
 * @param request 注册请求
 * @return 满足注册边界时返回 true
 */
bool IsValidRegistrationRequest(const dcp::worker::v1::RegisterPluginRequest& request);

/**
 * @brief 校验 Plugin 发布 endpoint 并提取端口
 * @param endpoint 待校验的发布地址
 * @return endpoint 语法合法、端口有效且非通配地址时返回端口
 */
std::optional<int> ExtractValidPluginEndpointPort(const std::string& endpoint);

/**
 * @brief 校验续租或注销使用的 route_key 与 instance_id
 * @param routeKey route_key
 * @param instanceId Plugin 进程实例 UUID
 * @return route_key 与 instance_id 有效时返回 true
 */
bool IsValidRouteAndInstance(const std::string& routeKey, const std::string& instanceId);

}  // namespace dcp

#endif  // DCP_WORKER_PLUGIN_REGISTRATION_PLUGIN_REGISTRATION_VALIDATOR_H
