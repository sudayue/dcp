/**
 * @file PluginMainHelper.h
 * @brief 插件握手协议
 *
 * 提供 DoHandshakeRpc 封装，供 host 侧（注册后反连验证）与 worker 侧（接收注册时反连握手）共用。
 */

#ifndef DCP_PLUGIN_COMMON_PLUGIN_MAIN_HELPER_H
#define DCP_PLUGIN_COMMON_PLUGIN_MAIN_HELPER_H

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

#endif  // DCP_PLUGIN_COMMON_PLUGIN_MAIN_HELPER_H
