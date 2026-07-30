/**
 * @file Registration/RegistrationOptions.h
 * @brief Plugin 注册握手默认参数(唯一权威,v3.1 §10.3)
 *
 * 业务代码通过 PluginHandshakeOptions 间接消费这些默认值;本文件是握手超时与重试参数的
 * 单一事实源,其他源文件、测试和文档不得重复硬编码。
 *
 * 注:v3.1 §10.3 提及"3 秒默认超时",当前 attemptTimeout 仍为 2000ms(沿用历史值,
 * 避免本轮行为变更);若需对齐 3s,在此处调整并补充回归测试即可。
 */

#ifndef DCP_WORKER_PLUGIN_REGISTRATION_REGISTRATION_OPTIONS_H
#define DCP_WORKER_PLUGIN_REGISTRATION_REGISTRATION_OPTIONS_H

#include <chrono>

namespace dcp {

/// Plugin 注册握手默认最大尝试次数
inline constexpr int kDefaultPluginHandshakeMaxAttempts = 10;

/// 单次 Handshake 尝试超时
inline constexpr std::chrono::milliseconds kDefaultPluginHandshakeAttemptTimeout{2000};

/// Handshake 总预算(跨所有尝试)
inline constexpr std::chrono::milliseconds kDefaultPluginHandshakeTotalBudget{20000};

/// Handshake 重试间隔
inline constexpr std::chrono::milliseconds kDefaultPluginHandshakeRetryDelay{50};

}  // namespace dcp

#endif  // DCP_WORKER_PLUGIN_REGISTRATION_REGISTRATION_OPTIONS_H
