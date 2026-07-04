/**
 * @file PortUtils.h
 * @brief 通用网络端口工具 — 分配空闲回环端口
 *
 * 纯 socket 工具，无插件/brpc 依赖。供测试代码与插件宿主进程共用。
 */

#ifndef DCP_COMMON_NET_PORT_UTILS_H
#define DCP_COMMON_NET_PORT_UTILS_H

namespace dcp {

/**
 * @brief 分配一个空闲的回环端口
 *
 * 创建临时 socket 绑定端口 0 取得系统分配的端口号后立即释放。
 *
 * @return 端口号，失败返回 -1
 */
int AllocateLoopbackPort();

}  // namespace dcp

#endif  // DCP_COMMON_NET_PORT_UTILS_H
