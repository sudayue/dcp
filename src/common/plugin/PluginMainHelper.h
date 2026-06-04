/**
 * @file PluginMainHelper.h
 * @brief 插件进程入口辅助
 *
 * 提供动态端口绑定、父进程通知、brpc 启动等插件进程通用辅助函数。
 */

#ifndef DCP_COMMON_PLUGIN_PLUGIN_MAIN_HELPER_H
#define DCP_COMMON_PLUGIN_PLUGIN_MAIN_HELPER_H

#include <unistd.h>

#include <string_view>

#include <brpc/server.h>

#include "PluginManifest.h"
#include "utils/log.h"

namespace dcp {

/**
 * @brief 分配一个空闲的回环端口
 *
 * 创建临时 socket 绑定端口 0 取得系统分配的端口号后立即释放。
 *
 * @return 端口号，失败返回 -1
 */
int AllocateLoopbackPort();

/**
 * @brief 判断是否为动态端口标记（localhost:0 / 127.0.0.1:0）
 */
bool IsDynamicEndpoint(std::string_view endpoint);

/**
 * @brief 启动 brpc Server 的配置选项
 */
struct StartServerOptions {
    brpc::Server* server = nullptr;
    std::string listenEndpoint;
    brpc::ServerOptions options;
    int maxRetries = 32;
};

/**
 * @brief 启动 brpc Server，动态端口时最多重试 maxRetries 次
 *
 * @param opts 启动配置（server、监听地址、ServerOptions、最大重试次数）
 * @param[out] outEndpoint 实际监听地址
 * @return true 启动成功，false 所有重试均失败
 */
bool StartServerWithRetry(const StartServerOptions& opts, std::string* outEndpoint);

}  // namespace dcp

#endif  // DCP_COMMON_PLUGIN_PLUGIN_MAIN_HELPER_H
