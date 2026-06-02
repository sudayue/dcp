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
#include <gflags/gflags.h>

#include "PluginManifest.h"
#include "utils/log.h"

DECLARE_string(listen_endpoint);
DECLARE_int32(startup_notify_fd);
DECLARE_string(manifest_path);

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
 * @brief 启动 brpc Server，动态端口时最多重试 maxRetries 次
 *
 * @param server brpc Server 实例
 * @param listenEndpoint 监听地址（如 localhost:0 表示动态端口）
 * @param options ServerOptions
 * @param outEndpoint [out] 实际监听地址
 * @param maxRetries 动态端口时的最大重试次数
 * @return true 启动成功，false 所有重试均失败
 */
inline bool StartServerWithRetry(brpc::Server* server,
                                  const std::string& listenEndpoint,
                                  const brpc::ServerOptions& options,
                                  std::string* outEndpoint,
                                  int maxRetries = 32) {
    if (IsDynamicEndpoint(listenEndpoint)) {
        for (int i = 0; i < maxRetries; ++i) {
            const int port = AllocateLoopbackPort();
            if (port <= 0) {
                continue;
            }
            *outEndpoint = "127.0.0.1:" + std::to_string(port);
            if (server->Start(outEndpoint->c_str(), &options) == 0) {
                return true;
            }
        }
        return false;
    }
    *outEndpoint = listenEndpoint;
    return server->Start(listenEndpoint.c_str(), &options) == 0;
}

}  // namespace dcp

#endif  // DCP_COMMON_PLUGIN_PLUGIN_MAIN_HELPER_H
