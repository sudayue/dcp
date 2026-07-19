/**
 * @file PluginConstants.h
 * @brief 插件子系统共享协议版本、SDK 结果码、字段边界与超时常量
 *
 * 集中管理 Worker、PluginHost、ModelManager 与插件进程之间
 * 使用的协议版本号、输入边界与超时常量，消除硬编码魔数与三方不一致风险。
 */

#ifndef DCP_PLUGINS_PLUGIN_CONSTANTS_H
#define DCP_PLUGINS_PLUGIN_CONSTANTS_H

#include <cstddef>
#include <cstdint>

namespace dcp {

// ===== 协议版本 =====

constexpr std::uint32_t kPluginProtocolVersion = 3;

// ===== IPlugin SDK 结果码 =====

constexpr int kPluginErrorOk = 0;
constexpr int kPluginErrorBusinessError = 2001;
constexpr int kPluginErrorAlgorithmInput = 2002;
constexpr int kPluginErrorAlgorithmRuntime = 2003;
constexpr int kPluginErrorAlgorithmOutput = 2004;
constexpr int kPluginErrorProtocolMismatch = 4001;
constexpr int kPluginErrorUnknownAlgorithm = 4004;
constexpr int kPluginErrorMissingParam = 4005;
constexpr int kPluginErrorTransportError = 7001;
constexpr int kPluginErrorInternal = 500;
constexpr int kPluginErrorRegistrationFailure = 409;

// ===== 注册字段边界 =====

constexpr std::size_t kMaxPluginIdBytes = 128;
constexpr std::size_t kMaxPluginEndpointBytes = 512;
constexpr std::size_t kMaxPluginVersionBytes = 64;
constexpr std::size_t kMaxPluginMetadataDigestBytes = 128;
constexpr std::size_t kMaxPluginTypeBytes = 32;
constexpr std::size_t kMaxPluginModelInfoBytes = 1024 * 1024;
constexpr std::size_t kMaxPluginAlgorithms = 256;
constexpr std::size_t kMaxPluginAlgorithmBytes = 128;

// ===== 超时 =====

constexpr std::int64_t kDefaultPluginTimeoutMs = 120000;
constexpr int kPluginConnectTimeoutMs = 3000;
constexpr int kPluginRegistrationRpcTimeoutMs = 3000;
constexpr std::int64_t kDefaultPluginLeaseTtlMs = 30000;
/// Worker 健康探测周期默认值（层 3 主动探测存活插件），生产环境 30s
constexpr std::int64_t kDefaultWorkerHealthProbeIntervalMs = 30000;

}  // namespace dcp

#endif  // DCP_PLUGINS_PLUGIN_CONSTANTS_H
