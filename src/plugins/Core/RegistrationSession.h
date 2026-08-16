/**
 * @file RegistrationSession.h
 * @brief Plugin 主动注册与续租会话
 */

#ifndef DCP_PLUGINS_CORE_REGISTRATION_SESSION_H
#define DCP_PLUGINS_CORE_REGISTRATION_SESSION_H

#include <chrono>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

#include "common/Plugin/PluginIdentity.h"
#include "plugin_registration.pb.h"

namespace dcp {

struct RegistrationSessionOptions
{
    std::string workerEndpoint;
    dcp::worker::v1::RegisterPluginRequest registrationRequest;
    std::optional<PluginInfo> plugin;
    std::string pluginEndpoint;
    std::chrono::milliseconds fallbackLeaseTtl{30000};
    std::chrono::milliseconds renewIntervalOverride{0};
    std::chrono::milliseconds initialRetryBackoff{1000};
};

/**
 * @class RegistrationSession
 * @brief 使用 plugin_id + instance_id 主动续租，Worker 重启后自动重新注册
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
    void Run();
    bool RegisterOnce();
    bool RenewOnce();
    bool RegisterV2Once();
    bool HeartbeatV2Once();
    void UnregisterOnce();
    bool WaitFor(std::chrono::milliseconds duration);
    std::chrono::milliseconds GetRenewInterval() const;
    void MarkLeaseInvalid();
    bool IsStopping() const;

    enum class State
    {
        kStopped,
        kStarting,
        kRunning,
        kStopping,
    };

    RegistrationSessionOptions m_options;
    mutable std::mutex m_mutex;
    std::condition_variable m_condition;
    std::thread m_thread;
    State m_state = State::kStopped;
    bool m_registered = false;
    std::chrono::milliseconds m_leaseTtl{30000};
};

}  // namespace dcp

#endif  // DCP_PLUGINS_CORE_REGISTRATION_SESSION_H
