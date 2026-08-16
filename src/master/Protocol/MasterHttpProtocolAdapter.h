/**
 * @file MasterHttpProtocolAdapter.h
 * @brief Master 北向 HTTP 合同的 protobuf 适配层
 */

#ifndef DCP_MASTER_PROTOCOL_MASTER_HTTP_PROTOCOL_ADAPTER_H
#define DCP_MASTER_PROTOCOL_MASTER_HTTP_PROTOCOL_ADAPTER_H

#include "common/Plugin/PluginIdentity.h"
#include "common_v2.pb.h"

namespace dcp {

/**
 * @brief 内部 PluginType 映射为北向 /plugins 协议枚举
 * @note /plugins 响应条目约定为 dcp.common.v2.Plugin（V3.5 §5.4），
 *       protobuf 细节收敛在本协议层，业务/网关层不感知 common_v2 定义。
 */
dcp::common::v2::Plugin::Type ToProtoPluginType(PluginType type) noexcept;

}  // namespace dcp

#endif  // DCP_MASTER_PROTOCOL_MASTER_HTTP_PROTOCOL_ADAPTER_H
