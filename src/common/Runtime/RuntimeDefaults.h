/**
 * @file RuntimeDefaults.h
 * @brief 跨进程运行时默认值
 */

#ifndef DCP_COMMON_RUNTIME_RUNTIME_DEFAULTS_H
#define DCP_COMMON_RUNTIME_RUNTIME_DEFAULTS_H

namespace dcp {

/** Master、Worker 与插件进程间通用的 brpc 协议。 */
inline constexpr const char* kBrpcProtocol = "baidu_std";

}  // namespace dcp

#endif  // DCP_COMMON_RUNTIME_RUNTIME_DEFAULTS_H
