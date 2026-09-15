/**
 * @file RegistrationSession.cpp
 * @brief Plugin 主动注册与心跳会话实现（C09.1-04 v2-only）
 */

#include "RegistrationSession.h"

#include <algorithm>
#include <utility>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>

#include <brpc/channel.h>
#include <brpc/controller.h>

#include "Log/Log.h"
#include "PluginRegistrationClientV2.h"
#include "plugins/PluginConstants.h"
#include "common/Plugin/PluginIdentity.h"

namespace dcp {
struct RegistrationSession::Impl
{
    Impl(RegistrationSessionOptions options);
    ~Impl();
    bool Start();
    void Stop();
    bool IsRegistered() const;

    void Run();
    bool RegisterV2Once();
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

namespace {

using dcp::kPluginRegistrationRpcTimeoutMs;
constexpr int kRegistrationMaxBackoffMs = 30000;

}  // namespace

RegistrationSession::Impl::Impl(RegistrationSessionOptions options) : m_options(std::move(options)) {}

RegistrationSession::Impl::~Impl()
{
    Stop();
}

bool RegistrationSession::Impl::Start()
{
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        m_condition.wait(lock, [this]() { return m_state != State::kStopping; });
        if (m_state == State::kRunning) {
            return m_registered;
        }
        if (m_state == State::kStarting) {
            m_condition.wait(lock, [this]() { return m_state != State::kStarting; });
            return m_state == State::kRunning && m_registered;
        }
        m_state = State::kStarting;
    }

    const bool initiallyRegistered = RegisterV2Once();
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        if (m_state == State::kStopping) {
            m_registered = false;
            m_state = State::kStopped;
            m_condition.notify_all();
            return false;
        }
        try {
            m_thread = std::thread(&RegistrationSession::Impl::Run, this);
        } catch (...) {
            m_state = State::kStopped;
            m_condition.notify_all();
            return false;
        }
        m_state = State::kRunning;
        m_condition.notify_all();
    }
    return initiallyRegistered;
}

void RegistrationSession::Impl::Stop()
{
    std::thread thread;
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        if (m_state == State::kStopped) {
            return;
        }
        if (m_state == State::kStopping) {
            m_condition.wait(lock, [this]() { return m_state == State::kStopped; });
            return;
        }
        if (m_state == State::kStarting) {
            m_state = State::kStopping;
            m_condition.notify_all();
            m_condition.wait(lock, [this]() { return m_state == State::kStopped; });
            return;
        }
        m_state = State::kStopping;
        thread = std::move(m_thread);
    }
    m_condition.notify_all();
    if (thread.joinable()) {
        thread.join();
    }
}

bool RegistrationSession::Impl::IsRegistered() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_registered;
}

void RegistrationSession::Impl::Run()
{
    int retryBackoffMs = static_cast<int>(m_options.initialRetryBackoff.count());
    while (!IsStopping()) {
        if (IsRegistered()) {
            if (WaitFor(m_options.heartbeatInterval)) {
                break;
            }
            if (!HeartbeatV2Once()) {
                MarkRegistrationInvalid();
            }
            retryBackoffMs = static_cast<int>(m_options.initialRetryBackoff.count());
            continue;
        }

        if (RegisterV2Once()) {
            retryBackoffMs = static_cast<int>(m_options.initialRetryBackoff.count());
            continue;
        }
        if (WaitFor(std::chrono::milliseconds(retryBackoffMs))) {
            break;
        }
        retryBackoffMs = std::min(retryBackoffMs * 2, kRegistrationMaxBackoffMs);
    }
    MarkRegistrationInvalid();
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_state = State::kStopped;
    }
    m_condition.notify_all();
}

bool RegistrationSession::Impl::RegisterV2Once()
{
    PluginRegistrationClientV2 client({m_options.workerEndpoint, kPluginRegistrationRpcTimeoutMs});
    const auto result = client.RegisterPlugin(m_options.plugin, m_options.pluginEndpoint, m_options.instanceId);
    if (!result.transportSucceeded || !result.success) {
        WARNLOG("Plugin v2 注册失败: instance_id=%s error=%s", m_options.instanceId.c_str(), result.message.c_str());
        return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    m_registered = true;
    INFOLOG("Plugin 注册会话已建立: instance_id=%s", m_options.instanceId.c_str());
    return true;
}

bool RegistrationSession::Impl::HeartbeatV2Once()
{
    PluginRegistrationClientV2 client({m_options.workerEndpoint, kPluginRegistrationRpcTimeoutMs});
    const auto result = client.PluginHeartbeat(m_options.pluginEndpoint, m_options.instanceId);
    return result.transportSucceeded && result.registered;
}

bool RegistrationSession::Impl::WaitFor(std::chrono::milliseconds duration)
{
    std::unique_lock<std::mutex> lock(m_mutex);
    return m_condition.wait_for(lock, duration, [this]() { return m_state == State::kStopping; });
}

void RegistrationSession::Impl::MarkRegistrationInvalid()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_registered = false;
}

bool RegistrationSession::Impl::IsStopping() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_state == State::kStopping;
}

RegistrationSession::RegistrationSession(RegistrationSessionOptions options)
    : m_impl(std::make_unique<Impl>(std::move(options)))
{
}

RegistrationSession::~RegistrationSession() = default;
bool RegistrationSession::Start()
{
    return m_impl->Start();
}

void RegistrationSession::Stop()
{
    m_impl->Stop();
}

bool RegistrationSession::IsRegistered() const
{
    return m_impl->IsRegistered();
}
}  // namespace dcp
