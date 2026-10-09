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

struct RegistrationSession::Impl
{
    enum class State
    {
        kStopped,
        kStarting,
        kRunning,
        kStopping,
    };

    struct Transition
    {
        bool completed = false;
        bool succeeded = false;
    };

    Impl(RegistrationSessionOptions sessionOptions, RegistrationTransport sessionTransport)
        : options(std::move(sessionOptions))
        , transport(std::move(sessionTransport))
    {
        if (!transport.registerPlugin || !transport.heartbeat || options.heartbeatInterval.count() <= 0 ||
            options.heartbeatInterval.count() > std::numeric_limits<int>::max() ||
            options.initialRetryBackoff.count() <= 0 ||
            options.initialRetryBackoff.count() > kRegistrationMaxBackoffMs) {
            throw std::invalid_argument("注册传输回调或会话时间配置无效");
        }
    }

    ~Impl() { Stop(); }

    bool Start()
    {
        std::shared_ptr<Transition> starting;
        {
            std::unique_lock<std::mutex> lock(mutex);
            while (state == State::kStopping) {
                const auto stopping = transition;
                condition.wait(lock, [&stopping] { return stopping->completed; });
            }
            if (state == State::kRunning) {
                return true;
            }
            if (state == State::kStarting) {
                starting = transition;
                condition.wait(lock, [&starting] { return starting->completed; });
                return starting->succeeded;
            }
            starting = std::make_shared<Transition>();
            auto preparedStop = std::make_shared<Transition>();
            transition = starting;
            stopTransition = std::move(preparedStop);
            state = State::kStarting;
        }
        RegisterOnce();
        std::lock_guard<std::mutex> lock(mutex);
        if (state == State::kStopping) {
            registered = false;
            state = State::kStopped;
            starting->completed = true;
            condition.notify_all();
            return false;
        }
        try {
            thread = std::thread([this] { Run(); });
        } catch (...) {
            registered = false;
            state = State::kStopped;
            starting->completed = true;
            condition.notify_all();
            return false;
        }
        state = State::kRunning;
        starting->succeeded = true;
        starting->completed = true;
        condition.notify_all();
        return true;
    }

    void Stop()
    {
        std::thread joining;
        std::shared_ptr<Transition> stopping;
        {
            std::unique_lock<std::mutex> lock(mutex);
            if (state == State::kStopped) {
                return;
            }
            if (state == State::kStopping) {
                stopping = transition;
                condition.wait(lock, [&stopping] { return stopping->completed; });
                return;
            }
            if (state == State::kStarting) {
                stopping = transition;
                state = State::kStopping;
                condition.notify_all();
                condition.wait(lock, [&stopping] { return stopping->completed; });
                return;
            }
            // 停止代际在 Start 接纳前预分配，停止路径不再分配等待状态。
            stopping = stopTransition;
            transition = stopping;
            state = State::kStopping;
            joining = std::move(thread);
            condition.notify_all();
        }
        if (joining.joinable()) {
            joining.join();
        }
        {
            std::lock_guard<std::mutex> lock(mutex);
            registered = false;
            state = State::kStopped;
            stopping->succeeded = true;
            stopping->completed = true;
            condition.notify_all();
        }
    }

    bool IsRegistered() const
    {
        std::lock_guard<std::mutex> lock(mutex);
        return registered && state == State::kRunning;
    }

    bool IsStopping() const
    {
        std::lock_guard<std::mutex> lock(mutex);
        return state == State::kStopping;
    }

    bool WaitFor(std::chrono::milliseconds duration)
    {
        std::unique_lock<std::mutex> lock(mutex);
        return condition.wait_for(lock, duration, [this] { return state == State::kStopping; });
    }

    bool RegisterOnce()
    {
        const auto result = CallTransport(transport.registerPlugin);
        if (!result.transportSucceeded || !result.accepted) {
            WARNLOG("Plugin 登记未被接受：%s", result.message.c_str());
            return false;
        }
        std::lock_guard<std::mutex> lock(mutex);
        registered = state != State::kStopping;
        return registered;
    }

    void Run()
    {
        auto backoff = options.initialRetryBackoff;
        while (!IsStopping()) {
            if (IsRegistered()) {
                if (WaitFor(options.heartbeatInterval)) {
                    break;
                }
                const auto result = CallTransport(transport.heartbeat);
                {
                    std::lock_guard<std::mutex> lock(mutex);
                    registered = state != State::kStopping && result.transportSucceeded && result.accepted;
                }
                backoff = options.initialRetryBackoff;
            } else {
                if (RegisterOnce()) {
                    backoff = options.initialRetryBackoff;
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

    RegistrationSessionOptions options;
    RegistrationTransport transport;
    mutable std::mutex mutex;
    std::condition_variable condition;
    State state = State::kStopped;
    bool registered = false;
    std::thread thread;
    std::shared_ptr<Transition> transition;
    std::shared_ptr<Transition> stopTransition;
};

RegistrationSession::RegistrationSession(RegistrationSessionOptions options, RegistrationTransport transport)
    : m_impl(std::make_unique<Impl>(std::move(options), std::move(transport)))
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
