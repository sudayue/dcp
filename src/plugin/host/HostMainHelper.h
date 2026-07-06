/**
 * @file HostMainHelper.h
 * @brief 插件宿主进程入口辅助
 *
 * 提供 brpc Server 启动辅助函数，供 dcp_plugin_host 使用。
 */

#ifndef DCP_PLUGIN_MODEL_MANAGER_HOST_MAIN_HELPER_H
#define DCP_PLUGIN_MODEL_MANAGER_HOST_MAIN_HELPER_H

#include <string>

#include <brpc/server.h>

#include "utils/log.h"

namespace dcp {

/**
 * @brief 启动 brpc Server 的配置选项
 */
struct StartServerOptions {
    brpc::Server* server = nullptr;
    std::string listenEndpoint;
    brpc::ServerOptions options;
};

/**
 * @brief 启动 brpc Server 并回填实际监听地址
 *
 * 固定端口与动态端口（listenEndpoint 形如 "host:0"）统一处理：直接 bind 到
 * listenEndpoint（端口 0 时由内核原子分配），事后从 listen_address() 读回真实地址。
 * 无需预分配端口、无 TOCTOU 竞争、无重试。
 *
 * @param opts 启动配置（server、监听地址、ServerOptions）
 * @param[out] outEndpoint 实际监听地址（"ip:port"）
 * @return true 启动成功，false bind 失败
 */
bool StartServer(const StartServerOptions& opts, std::string* outEndpoint);

}  // namespace dcp

#endif  // DCP_PLUGIN_MODEL_MANAGER_HOST_MAIN_HELPER_H
