/**
 * @file PluginDescriptorValidation.h
 * @brief 共享 Plugin 描述符语义校验与路由生成
 */

#ifndef DCP_COMMON_PROTOCOL_PLUGIN_DESCRIPTOR_VALIDATION_H
#define DCP_COMMON_PROTOCOL_PLUGIN_DESCRIPTOR_VALIDATION_H

#include <optional>
#include <string>
#include <vector>

#include "plugin_descriptor.pb.h"

namespace dcp {

/**
 * @brief 校验 PluginDescriptor 的类型、详情和正数身份不变量
 * @param descriptor 待校验描述符
 * @return 描述符满足架构合同时返回 true
 */
bool IsValidPluginDescriptor(const dcp::v1::PluginDescriptor& descriptor);

/**
 * @brief 根据合法描述符生成规范 route_key
 * @param descriptor Plugin 描述符
 * @return 合法时返回 model/<id> 或 host/<id>，否则返回空
 */
std::optional<std::string> BuildPluginRouteKey(const dcp::v1::PluginDescriptor& descriptor);

/**
 * @brief 提取 Model algorithm 或 Host capabilities
 * @param descriptor Plugin 描述符
 * @return 描述符中的规范能力列表；非法描述符返回空列表
 */
std::vector<std::string> ListPluginCapabilities(const dcp::v1::PluginDescriptor& descriptor);

}  // namespace dcp

#endif  // DCP_COMMON_PROTOCOL_PLUGIN_DESCRIPTOR_VALIDATION_H
