/** @file PluginHostApp.cpp
 * @brief 通用宿主装配、失败回滚和停止资源顺序。
 */

#include "PluginHostApp.h"

#include <chrono>
#include <condition_variable>
#include <exception>
#include <mutex>
#include <stdexcept>
#include <utility>

#include <brpc/server.h>

#include "HostProcessExitGuard.h"
#include "PluginHostGeneration.h"
#include "infra/log/Log.h"

namespace dcp::plugin {
struct PluginHostApp::Impl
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
        std::string error;
    };

    Impl(PluginProcessOptions processOptions, PluginLoader pluginLoader)
        : options(std::move(processOptions))
        , loader(std::move(pluginLoader))
    {
        ValidatePluginProcessOptions(options);
        if (!loader) {
            throw std::invalid_argument("插件加载回调不得为空");
        }
    }

    ~Impl()
    {
        if (!Stop()) {
            // 代次仍在本对象中，在任何组件析构前失败退出，避免销毁仍被借用的动态库和服务。
            HostProcessExitGuard::Fail();
        }
    }

    bool Start(std::string& error)
    {
        std::shared_ptr<Transition> starting;
        std::shared_ptr<PluginShutdown> signal;
        {
            std::unique_lock<std::mutex> lock(mutex);
            error.clear();
            if (state == State::kRunning) {
                return true;
            }
            if (state == State::kStopping) {
                error = "插件正在停止";
                return false;
            }
            if (state == State::kStarting) {
                starting = transition;
                condition.wait(lock, [&starting] { return starting->completed; });
                error = starting->error;
                return starting->succeeded;
            }
            if (!cleanupSucceeded) {
                error = "上次实际执行未排空，当前宿主拒绝重启";
                return false;
            }
            starting = std::make_shared<Transition>();
            auto preparedStop = std::make_shared<Transition>();
            if (shutdown->Deadline() != std::chrono::steady_clock::time_point::max()) {
                shutdown = std::make_shared<PluginShutdown>();
            }
            signal = shutdown;
            stopTransition = std::move(preparedStop);
            transition = starting;
            state = State::kStarting;
        }
        std::unique_ptr<PluginHostGeneration> built;
        bool succeeded = false;
        bool clean = true;
        std::string failure;
        try {
            built = std::make_unique<PluginHostGeneration>(options, loader, signal);
            succeeded = built->Start(failure);
        } catch (const std::exception& exception) {
            failure = "插件启动异常：" + std::string(exception.what());
        } catch (...) {
            failure = "插件启动发生未知异常";
        }
        if (!succeeded && built) {
            signal->Request(options.shutdownTimeout);
            clean = built->Drain();
            if (clean) {
                built.reset();
            }
        }
        {
            std::lock_guard<std::mutex> lock(mutex);
            components = std::move(built);
            cleanupSucceeded = clean;
            state = succeeded ? State::kRunning : State::kStopped;
            starting->succeeded = succeeded;
            starting->error = succeeded ? std::string{} : std::move(failure);
            starting->completed = true;
            error = starting->error;
            condition.notify_all();
        }
        return succeeded;
    }

    bool Stop()
    {
        std::shared_ptr<Transition> stopping;
        std::unique_ptr<PluginHostGeneration> closing;
        std::shared_ptr<PluginShutdown> signal;
        {
            std::unique_lock<std::mutex> lock(mutex);
            while (state == State::kStarting) {
                const auto starting = transition;
                condition.wait(lock, [&starting] { return starting->completed; });
            }
            if (state == State::kStopped && cleanupSucceeded) {
                return true;
            }
            if (state == State::kStopping) {
                stopping = transition;
                condition.wait(lock, [&stopping] { return stopping->completed; });
                return stopping->succeeded;
            }
            if (stopTransition->completed) {
                try {
                    stopTransition = std::make_shared<Transition>();
                } catch (...) {
                    return false;
                }
            }
            stopping = stopTransition;
            transition = stopping;
            state = State::kStopping;
            signal = shutdown;
            closing = std::move(components);
        }
        signal->Request(options.shutdownTimeout);
        const bool clean = closing->Drain();
        if (clean) {
            closing.reset();
        }
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (!clean) {
                components = std::move(closing);
            }
            cleanupSucceeded = clean;
            state = State::kStopped;
            stopping->succeeded = clean;
            stopping->completed = true;
            condition.notify_all();
        }
        return clean;
    }

    PluginProcessOptions options;
    PluginLoader loader;
    mutable std::mutex mutex;
    std::condition_variable condition;
    State state = State::kStopped;
    bool cleanupSucceeded = true;
    std::shared_ptr<Transition> transition;
    std::shared_ptr<Transition> stopTransition;
    std::shared_ptr<PluginShutdown> shutdown = std::make_shared<PluginShutdown>();
    std::unique_ptr<PluginHostGeneration> components;
};

PluginHostApp::PluginHostApp(PluginProcessOptions options, PluginLoader loader)
    : m_impl(std::make_unique<Impl>(std::move(options), std::move(loader)))
{
}

PluginHostApp::~PluginHostApp() = default;

bool PluginHostApp::Start(std::string& error)
{
    return m_impl->Start(error);
}

bool PluginHostApp::Stop()
{
    return m_impl->Stop();
}

bool PluginHostApp::RunUntilAskedToQuit()
{
    std::shared_ptr<PluginShutdown> signal;
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        if (m_impl->state != Impl::State::kRunning) {
            return false;
        }
        signal = m_impl->shutdown;
    }
    while (!brpc::IsAskedToQuit() && !signal->WaitForRequest(std::chrono::milliseconds(50))) {
    }
    return !signal->Faulted();
}

std::optional<PluginHostStatus> PluginHostApp::Status() const
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (m_impl->state != Impl::State::kRunning) {
        return std::nullopt;
    }
    return m_impl->components->Status();
}

std::shared_ptr<PluginShutdown> PluginHostApp::ShutdownSignal() const
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    return m_impl->shutdown;
}

}  // namespace dcp::plugin
