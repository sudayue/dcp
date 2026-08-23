/**
 * @file PluginConstants.h
 * @brief 插件子系统共享协议版本、结果码、字段边界与超时常量
 *
 * 集中管理 Worker、PluginHost、ModelHost 与插件进程之间
 * 使用的协议版本号、输入边界与超时常量，消除硬编码魔数与三方不一致风险。
 */

#ifndef DCP_PLUGINS_PLUGIN_CONSTANTS_H
#define DCP_PLUGINS_PLUGIN_CONSTANTS_H

#include <cstdint>

namespace dcp {

// ===== 协议版本 =====

constexpr std::uint32_t kPluginProtocolVersion = 3;

// ===== IPlugin 共享结果码 =====
// 仅保留实际使用者；其余历史结果码随 v1 元数据链删除

constexpr int kPluginErrorOk = 0;
constexpr int kPluginErrorAlgorithmRuntime = 2003;
constexpr int kPluginErrorMissingParam = 4005;

// ===== 超时 =====
// 默认值与 PluginClientOptions / RegistrationSession 的实际取值保持单点一致

constexpr std::int64_t kDefaultPluginCalculateTimeoutMs = 120000;
constexpr int kPluginConnectTimeoutMs = 3000;
constexpr int kPluginRegistrationRpcTimeoutMs = 3000;
constexpr std::int64_t kDefaultPluginHeartbeatTimeoutMs = 15000;

}  // namespace dcp

#endif  // DCP_PLUGINS_PLUGIN_CONSTANTS_H
