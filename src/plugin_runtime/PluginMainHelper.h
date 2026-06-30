/**
 * @file PluginMainHelper.h
 * @brief 插件进程入口辅助
 *
 * 提供动态端口绑定、父进程通知、brpc 启动等插件进程通用辅助函数。
 */

#ifndef DCP_PLUGIN_RUNTIME_PLUGIN_MAIN_HELPER_H
#define DCP_PLUGIN_RUNTIME_PLUGIN_MAIN_HELPER_H

#include <unistd.h>

#include <string>

#include <brpc/server.h>

#include "plugin/PluginManifest.h"
#include "utils/log.h"

// 前向声明
namespace dcp {
namespace plugin {
namespace v1 {
class PluginRuntimeService_Stub;
}  // namespace v1
}  // namespace plugin
}  // namespace dcp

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

/**
 * @brief 执行单次 Handshake RPC 调用，校验协议版本
 *
 * 封装 Handshake RPC 的构造、发送和基础校验逻辑。
 * 调用方负责提供已初始化的 Stub、设置期望的协议版本号和超时，
 * 并在失败时自行决定重试策略。
 *
 * @param stub 已连接对端的 PluginRuntimeService_Stub
 * @param expectedProtocolVersion 期望的协议版本号
 * @param timeoutMs 单次 RPC 超时（毫秒）
 * @return true 如果 code==0 且 protocol_version 匹配
 */
bool DoHandshakeRpc(dcp::plugin::v1::PluginRuntimeService_Stub& stub,
                    int expectedProtocolVersion,
                    int timeoutMs);

}  // namespace dcp

#endif  // DCP_PLUGIN_RUNTIME_PLUGIN_MAIN_HELPER_H
