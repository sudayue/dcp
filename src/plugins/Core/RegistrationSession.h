/**
 * @file RegistrationSession.h
 * @brief Plugin 主动注册与心跳会话（C09.1-04 v2-only）
 */

#ifndef DCP_PLUGINS_CORE_REGISTRATION_SESSION_H
#define DCP_PLUGINS_CORE_REGISTRATION_SESSION_H

#include <chrono>
#include <memory>
#include <string>

#include "common/Plugin/PluginIdentity.h"

namespace dcp {

struct RegistrationSessionOptions
{
    std::string workerEndpoint;
    PluginInfo plugin;
    std::string instanceId;
    std::string pluginEndpoint;
    std::chrono::milliseconds heartbeatInterval{5000};
    std::chrono::milliseconds initialRetryBackoff{1000};
};

/**
 * @class RegistrationSession
 * @brief 使用 endpoint + instance_id 发送 v2 注册与心跳，Worker 重启后自动重新注册
 */
class RegistrationSession
{
public:
    explicit RegistrationSession(RegistrationSessionOptions options);
    ~RegistrationSession();

    RegistrationSession(const RegistrationSession&) = delete;
    RegistrationSession& operator=(const RegistrationSession&) = delete;

    bool Start();
    void Stop();
    bool IsRegistered() const;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

}  // namespace dcp

#endif  // DCP_PLUGINS_CORE_REGISTRATION_SESSION_H
