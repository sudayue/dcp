/** @file PluginRegistrationClient.h
 * @brief v4 插件注册和续租的窄客户端。
 */
#ifndef DCP_PLUGINS_FRAMEWORK_REGISTRATION_PLUGIN_REGISTRATION_CLIENT_H
#define DCP_PLUGINS_FRAMEWORK_REGISTRATION_PLUGIN_REGISTRATION_CLIENT_H

#include <string>

#include "RegistrationSession.h"
#include "contracts/PluginDescriptor.h"

namespace dcp {

struct PluginRegistrationClientOptions
{
    std::string platformEndpoint;
    int timeoutMs = 3000;
};

/** @brief 每次交互拥有 Channel 和 Controller，使用有界期限且不自动重发。 */
class PluginRegistrationClient final
{
public:
    explicit PluginRegistrationClient(PluginRegistrationClientOptions options);

    RegistrationAttempt RegisterPlugin(
        const PluginDescriptor& plugin, const std::string& endpoint, const std::string& instanceId,
        const std::string& instanceName, const std::optional<PluginInstancePolicy>& policy = std::nullopt
    ) const;
    RegistrationAttempt PluginHeartbeat(const std::string& endpoint, const std::string& instanceId) const;

private:
    PluginRegistrationClientOptions m_options;
};

}  // namespace dcp
#endif  // DCP_PLUGINS_FRAMEWORK_REGISTRATION_PLUGIN_REGISTRATION_CLIENT_H
