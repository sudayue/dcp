/**
 * @file RegistrationSession.h
 * @brief Plugin 主动注册与心跳会话
 */

#ifndef DCP_PLUGINS_CORE_REGISTRATION_SESSION_H
#define DCP_PLUGINS_CORE_REGISTRATION_SESSION_H

#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>

namespace brpc {
class Channel;
}

#include "common/Plugin/PluginIdentity.h"
#include "plugin_registration.pb.h"

namespace dcp {

struct RegistrationSessionOptions
{
    std::string workerEndpoint;
    dcp::worker::v1::RegisterPluginRequest registrationRequest;
    PluginInfo plugin;
    std::string pluginEndpoint;
    std::chrono::milliseconds heartbeatInterval{10000};
    std::chrono::milliseconds initialRetryBackoff{1000};
};

/**
 * @class RegistrationSession
 * @brief 使用 endpoint + instance_id 发送心跳，Worker 重启后自动重新注册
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
    bool RegisterV2Once();
    void TryLegacyMetadataFeed(brpc::Channel& channel);
    bool HeartbeatV2Once();
    bool WaitFor(std::chrono::milliseconds duration);
    void MarkRegistrationInvalid();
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
};

}  // namespace dcp

#endif  // DCP_PLUGINS_CORE_REGISTRATION_SESSION_H
