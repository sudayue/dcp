/**
 * @file Registration/RegistrationOptions.h
 * @brief Plugin 注册握手默认参数(唯一权威,v3.1 §10.3)
 *
 * 业务代码通过 PluginHandshakeOptions 间接消费该默认值；本文件是 Worker 单次反向握手
 * 默认超时的唯一事实源，其他源文件、测试和文档不得重复硬编码。
 */

#ifndef DCP_WORKER_PLUGIN_REGISTRATION_REGISTRATION_OPTIONS_H
#define DCP_WORKER_PLUGIN_REGISTRATION_REGISTRATION_OPTIONS_H

#include <chrono>

namespace dcp {

/// Worker 单次反向 Handshake 默认超时
inline constexpr std::chrono::milliseconds kDefaultPluginHandshakeTimeout{3000};

}  // namespace dcp

#endif  // DCP_WORKER_PLUGIN_REGISTRATION_REGISTRATION_OPTIONS_H
