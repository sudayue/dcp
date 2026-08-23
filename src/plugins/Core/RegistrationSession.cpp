/**
 * @file RegistrationSession.cpp
 * @brief Plugin 主动注册与心跳会话实现（C09.1-04 v2-only）
 */

#include "RegistrationSession.h"

#include <algorithm>
#include <utility>

#include <brpc/channel.h>
#include <brpc/controller.h>

#include "Log/Log.h"
#include "PluginRegistrationClientV2.h"
#include "plugins/PluginConstants.h"

namespace dcp {

namespace {

using dcp::kPluginRegistrationRpcTimeoutMs;
constexpr int kRegistrationMaxBackoffMs = 30000;

}  // namespace

RegistrationSession::RegistrationSession(RegistrationSessionOptions options) : m_options(std::move(options)) {}

RegistrationSession::~RegistrationSession()
{
    Stop();
}

bool RegistrationSession::Start()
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
            m_thread = std::thread(&RegistrationSession::Run, this);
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

void RegistrationSession::Stop()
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

bool RegistrationSession::IsRegistered() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_registered;
}

void RegistrationSession::Run()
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

bool RegistrationSession::RegisterV2Once()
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

bool RegistrationSession::HeartbeatV2Once()
{
    PluginRegistrationClientV2 client({m_options.workerEndpoint, kPluginRegistrationRpcTimeoutMs});
    const auto result = client.PluginHeartbeat(m_options.pluginEndpoint, m_options.instanceId);
    return result.transportSucceeded && result.registered;
}

bool RegistrationSession::WaitFor(std::chrono::milliseconds duration)
{
    std::unique_lock<std::mutex> lock(m_mutex);
    return m_condition.wait_for(lock, duration, [this]() { return m_state == State::kStopping; });
}

void RegistrationSession::MarkRegistrationInvalid()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_registered = false;
}

bool RegistrationSession::IsStopping() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_state == State::kStopping;
}

}  // namespace dcp
