/** @file PluginRegistrationClient.h
 * @brief v13 插件注册和续租的窄客户端。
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

/** @brief 编码已由宿主接纳的固定实例广告，返回登记与续租端口。
 * 两个端口分别拥有不可变消息；每次交互拥有 Channel/Controller，期限有界且不自动重发。
 * 传输配置与广告由宿主装配入口负责校验，远端目录独立接纳网络输入。
 * 后续重登记复用消息；Channel 初始化与网络失败作为实际交互结果返回。
 */
RegistrationTransport PreparePluginRegistration(
    PluginRegistrationClientOptions options, PluginInstanceAdvertisement instance
);

}  // namespace dcp
#endif  // DCP_PLUGINS_FRAMEWORK_REGISTRATION_PLUGIN_REGISTRATION_CLIENT_H
