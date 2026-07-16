/**
 * @file PluginConstants.h
 * @brief 插件子系统共享常量（错误码 + 协议版本 + 超时）
 *
 * 集中管理 Worker、PluginHost、ModelManager 与插件进程之间
 * 使用的协议版本号与错误码常量，消除硬编码魔数与三方不一致风险。
 *
 * 错误码分段：
 *   0        — 成功
 *   2001~2004 — 业务层错误
 *   4001     — Handshake 协议版本不匹配
 *   4004     — 未知算法 / 算法未注册
 *   4005     — 缺少必要参数
 *   7001     — 传输层错误
 */

#ifndef DCP_COMMON_PLUGIN_CONSTANTS_H
#define DCP_COMMON_PLUGIN_CONSTANTS_H

#include <cstdint>

namespace dcp {

// ===== 协议版本 =====

constexpr int kPluginProtocolVersion = 3;

// ===== 错误码 =====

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

// ===== 超时 =====

constexpr int64_t kDefaultPluginTimeoutMs = 120000;
constexpr int kPluginConnectTimeoutMs = 3000;
constexpr int kPluginRegistrationRetryCount = 5;
constexpr int kPluginRegistrationRpcTimeoutMs = 3000;
constexpr int64_t kDefaultPluginLeaseTtlMs = 30000;

}  // namespace dcp

#endif  // DCP_COMMON_PLUGIN_CONSTANTS_H
