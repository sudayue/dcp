/** @file PluginRegistrationClient.h
 * @brief v12 插件注册和续租的窄客户端。
 */
#ifndef DCP_PLUGINS_FRAMEWORK_REGISTRATION_PLUGIN_REGISTRATION_CLIENT_H
#define DCP_PLUGINS_FRAMEWORK_REGISTRATION_PLUGIN_REGISTRATION_CLIENT_H

#include <string>

#include "RegistrationSession.h"
#include "contracts/PluginContract.h"

namespace dcp {

struct PluginRegistrationClientOptions
{
    std::string platformEndpoint;
    int timeout = 3000;  ///< 单次登记控制面 RPC 期限，单位毫秒。
};

/** @brief 校验并编码一次固定实例广告，返回登记与续租端口。
 * 两个端口分别拥有不可变消息；每次交互拥有 Channel/Controller，期限有界且不自动重发。
 * 配置或实例广告非法时抛出 std::invalid_argument，之后重登记不再重复静态校验/编码。
 */
RegistrationTransport PreparePluginRegistration(
    PluginRegistrationClientOptions options, PluginInstanceAdvertisement instance
);

}  // namespace dcp
#endif  // DCP_PLUGINS_FRAMEWORK_REGISTRATION_PLUGIN_REGISTRATION_CLIENT_H
