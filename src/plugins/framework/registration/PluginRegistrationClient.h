/** @file PluginRegistrationClient.h
 * @brief 插件注册和续租的窄客户端。
 */
#ifndef DCP_PLUGINS_FRAMEWORK_REGISTRATION_PLUGIN_REGISTRATION_CLIENT_H
#define DCP_PLUGINS_FRAMEWORK_REGISTRATION_PLUGIN_REGISTRATION_CLIENT_H

#include <string>

#include "RegistrationSession.h"
#include "contracts/PluginRegistration.h"

namespace dcp {

struct PluginRegistrationClientOptions
{
    std::string platformEndpoint;
    int timeout = 3000;  ///< 单次登记控制面 RPC 期限，单位毫秒。
};

/** @brief 冻结实例广告并建立共享登记客户端，返回登记、续租与注销端口。
 * 客户端集中维护申请标识和会话票据；网络失败重试原申请或原提交，明确拒绝才重新握手。
 * 每次 RPC 拥有有界 Controller 且不自动重发；一次新登记最多执行申请和提交两次 RPC。
 * 握手双向核对协议版本；心跳只操作当前票据，注销后不再复用旧票据。
 * 传输配置与广告由宿主装配入口负责校验，远端目录独立接纳网络输入。
 */
RegistrationTransport PreparePluginRegistration(
    PluginRegistrationClientOptions options, PluginInstanceAdvertisement instance
);

}  // namespace dcp
#endif  // DCP_PLUGINS_FRAMEWORK_REGISTRATION_PLUGIN_REGISTRATION_CLIENT_H
