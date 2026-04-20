/**
 * @file PluginConstants.h
 * @brief 插件子系统共享常量定义
 *
 * 集中管理 Worker、PluginRuntimeManager、PluginRuntimeInProcess 与插件进程之间
 * 使用的协议版本号与错误码常量，消除硬编码魔数与三方不一致风险。
 *
 * 错误码分段：
 *   0        — 成功
 *   2001     — 业务层错误（算法执行失败）
 *   4001     — Handshake 协议版本不匹配
 *   4004     — 未知算法 / 算法未注册
 *   4005     — 缺少必要参数
 *   7001     — 传输层错误（brpc 失败 / 进程不可用）
 */

#ifndef DCP_COMMON_PLUGIN_PLUGIN_CONSTANTS_H
#define DCP_COMMON_PLUGIN_PLUGIN_CONSTANTS_H

namespace dcp {

/** Worker 与插件进程约定的协议版本号，变更需双方同步 */
constexpr int kPluginProtocolVersion = 1;

// ===== 错误码 =====

/** 成功 */
constexpr int kPluginErrorOk = 0;

/** 业务层错误（算法执行返回非零） */
constexpr int kPluginErrorBusinessError = 2001;

/** Handshake 协议版本不匹配 */
constexpr int kPluginErrorProtocolMismatch = 4001;

/** 未知算法 / 算法未注册（统一使用 4004，与插件侧 proto 响应一致） */
constexpr int kPluginErrorUnknownAlgorithm = 4004;

/** 缺少必要参数（如 output_dir） */
constexpr int kPluginErrorMissingParam = 4005;

/** 传输层错误（brpc 失败 / 插件进程不可用） */
constexpr int kPluginErrorTransportError = 7001;

}  // namespace dcp

#endif  // DCP_COMMON_PLUGIN_PLUGIN_CONSTANTS_H
