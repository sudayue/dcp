/** @file RegistrationSession.cpp
 * @brief 注册事实、重试等待与串行生命周期；所有传输回调在锁外执行。
 */

#include "RegistrationSession.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <exception>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>

#include "infra/log/Log.h"

namespace dcp {
namespace {
constexpr int kRegistrationMaxBackoffMs = 30000;

RegistrationAttempt CallTransport(const std::function<RegistrationAttempt()>& call) noexcept
{
    try {
        return call();
    } catch (const std::exception& error) {
        WARNLOG("插件注册传输异常：%s", error.what());
    } catch (...) {
        WARNLOG("插件注册传输发生未知异常");
    }
    return {};
}

}  // namespace

RegistrationSession::RegistrationSession(RegistrationSessionOptions options, RegistrationTransport transport)
    : m_options(std::move(options))
    , m_transport(std::move(transport))
{
    if (!m_transport.registerPlugin || !m_transport.heartbeat || m_options.heartbeatInterval.count() <= 0 ||
        m_options.heartbeatInterval.count() > std::numeric_limits<int>::max() ||
        m_options.initialRetryBackoff.count() <= 0 ||
        m_options.initialRetryBackoff.count() > kRegistrationMaxBackoffMs) {
        throw std::invalid_argument("注册传输回调或会话时间配置无效");
    }
}

RegistrationSession::~RegistrationSession()
{
    Stop();
}

bool RegistrationSession::Start()
{
    std::shared_ptr<Transition> starting;
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        while (m_state == State::kStopping) {
            const auto stopping = m_transition;
            m_condition.wait(lock, [&stopping] { return stopping->completed; });
        }
        if (m_state == State::kRunning) {
            return true;
        }
        if (m_state == State::kStarting) {
            starting = m_transition;
            m_condition.wait(lock, [&starting] { return starting->completed; });
            return starting->succeeded;
        }
        starting = std::make_shared<Transition>();
        auto preparedStop = std::make_shared<Transition>();
        m_transition = starting;
        m_stopTransition = std::move(preparedStop);
        m_state = State::kStarting;
    }
    RegisterOnce();
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_state == State::kStopping) {
        m_registered = false;
        m_state = State::kStopped;
        starting->completed = true;
        m_condition.notify_all();
        return false;
    }
    try {
        m_thread = std::thread([this] { Run(); });
    } catch (...) {
        m_registered = false;
        m_state = State::kStopped;
        starting->completed = true;
        m_condition.notify_all();
        return false;
    }
    m_state = State::kRunning;
    starting->succeeded = true;
    starting->completed = true;
    m_condition.notify_all();
    return true;
}

void RegistrationSession::Stop()
{
    std::thread joining;
    std::shared_ptr<Transition> stopping;
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        if (m_state == State::kStopped) {
            return;
        }
        if (m_state == State::kStopping) {
            stopping = m_transition;
            m_condition.wait(lock, [&stopping] { return stopping->completed; });
            return;
        }
        if (m_state == State::kStarting) {
            stopping = m_transition;
            m_state = State::kStopping;
            m_condition.notify_all();
            m_condition.wait(lock, [&stopping] { return stopping->completed; });
            return;
        }
        // 停止代际在 Start 接纳前预分配，停止路径不再分配等待状态。
        stopping = m_stopTransition;
        m_transition = stopping;
        m_state = State::kStopping;
        joining = std::move(m_thread);
        m_condition.notify_all();
    }
    if (joining.joinable()) {
        joining.join();
    }
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_registered = false;
        m_state = State::kStopped;
        stopping->succeeded = true;
        stopping->completed = true;
        m_condition.notify_all();
    }
}

bool RegistrationSession::IsRegistered() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_registered && m_state == State::kRunning;
}

bool RegistrationSession::IsStopping() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_state == State::kStopping;
}

bool RegistrationSession::WaitUntilRegistered(
    std::chrono::steady_clock::time_point deadline, std::function<bool()> interrupted
)
{
    std::unique_lock<std::mutex> lock(m_mutex);
    const auto generation = m_transition;
    while (true) {
        lock.unlock();
        const bool cancelled = interrupted && interrupted();
        lock.lock();
        if (cancelled || !generation || generation != m_transition || m_state == State::kStopped ||
            m_state == State::kStopping) {
            return false;
        }
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) {
            return false;
        }
        if (m_registered && m_state == State::kRunning) {
            return true;
        }
        m_condition.wait_until(lock, std::min(deadline, now + std::chrono::milliseconds(50)));
    }
}

bool RegistrationSession::WaitFor(std::chrono::milliseconds duration)
{
    std::unique_lock<std::mutex> lock(m_mutex);
    return m_condition.wait_for(lock, duration, [this] { return m_state == State::kStopping; });
}

bool RegistrationSession::RegisterOnce()
{
    const auto result = CallTransport(m_transport.registerPlugin);
    if (!result.transportSucceeded || !result.accepted) {
        WARNLOG("Plugin 登记未被接受：%s", result.message.c_str());
        return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    m_registered = m_state != State::kStopping;
    m_condition.notify_all();
    return m_registered;
}

void RegistrationSession::Run()
{
    auto backoff = m_options.initialRetryBackoff;
    while (!IsStopping()) {
        if (IsRegistered()) {
            if (WaitFor(m_options.heartbeatInterval)) {
                break;
            }
            const auto result = CallTransport(m_transport.heartbeat);
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                m_registered = m_state != State::kStopping && result.transportSucceeded && result.accepted;
            }
            backoff = m_options.initialRetryBackoff;
        } else {
            if (RegisterOnce()) {
                backoff = m_options.initialRetryBackoff;
            } else {
                if (WaitFor(backoff)) {
                    break;
                }
                backoff = std::min(backoff * 2, std::chrono::milliseconds(kRegistrationMaxBackoffMs));
            }
        }
    }
    // 停止事实由 Stop 在 join 完成后发布，防止下一次 Start 越过旧维护线程的尾部。
}

}  // namespace dcp
