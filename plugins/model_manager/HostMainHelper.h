/**
 * @file HostMainHelper.h
 * @brief 模型管理插件进程入口辅助
 *
 * 提供动态端口绑定、brpc Server 启动等辅助函数。
 * 原 PluginMainHelper 中仅被 dcp_plugin_host 使用的部分。
 */

#ifndef DCP_PLUGIN_MODEL_MANAGER_HOST_MAIN_HELPER_H
#define DCP_PLUGIN_MODEL_MANAGER_HOST_MAIN_HELPER_H

#include <string>

#include <brpc/server.h>

#include "utils/log.h"

namespace dcp {

/**
 * @brief 判断是否为动态端口标记（localhost:0 / 127.0.0.1:0）
 */
bool IsDynamicEndpoint(const std::string& endpoint);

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

#endif  // DCP_PLUGIN_MODEL_MANAGER_HOST_MAIN_HELPER_H
