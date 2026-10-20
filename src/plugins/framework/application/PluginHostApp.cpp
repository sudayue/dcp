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
PluginHostApp::PluginHostApp(PluginProcessOptions options, PluginCreator creator)
    : m_options(std::move(options))
    , m_creator(std::move(creator))
{
    ValidatePluginProcessOptions(m_options);
    if (!m_creator) {
        throw std::invalid_argument("插件创建规则不得为空");
    }
}

PluginHostApp::~PluginHostApp()
{
    if (!Stop()) {
        // 代次仍在本对象中，在任何组件析构前失败退出，避免销毁仍被借用的动态库和服务。
        HostProcessExitGuard::Fail();
    }
}

bool PluginHostApp::Start(std::string& error)
{
    std::shared_ptr<Transition> starting;
    std::shared_ptr<PluginShutdown> signal;
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        error.clear();
        if (m_state == State::kRunning) {
            return true;
        }
        if (m_state == State::kStopping) {
            error = "插件正在停止";
            return false;
        }
        if (m_state == State::kStarting) {
            starting = m_transition;
            m_condition.wait(lock, [&starting] { return starting->completed; });
            error = starting->error;
            return starting->succeeded;
        }
        if (!m_cleanupSucceeded) {
            error = "上次实际执行未排空，当前宿主拒绝重启";
            return false;
        }
        starting = std::make_shared<Transition>();
        auto preparedStop = std::make_shared<Transition>();
        if (m_shutdown->Deadline() != std::chrono::steady_clock::time_point::max()) {
            m_shutdown = std::make_shared<PluginShutdown>();
        }
        signal = m_shutdown;
        m_stopTransition = std::move(preparedStop);
        m_transition = starting;
        m_state = State::kStarting;
    }
    std::unique_ptr<PluginHostGeneration> built;
    bool succeeded = false;
    bool clean = true;
    std::string failure;
    try {
        built = std::make_unique<PluginHostGeneration>(m_options, m_creator, signal);
        succeeded = built->Start(failure);
    } catch (const std::exception& exception) {
        failure = "插件启动异常：" + std::string(exception.what());
    } catch (...) {
        failure = "插件启动发生未知异常";
    }
    if (!succeeded && built) {
        signal->Request(m_options.shutdownTimeout);
        clean = built->Drain();
        if (clean) {
            built.reset();
        }
    }
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_components = std::move(built);
        m_cleanupSucceeded = clean;
        m_state = succeeded ? State::kRunning : State::kStopped;
        starting->succeeded = succeeded;
        starting->error = succeeded ? std::string{} : std::move(failure);
        starting->completed = true;
        error = starting->error;
        m_condition.notify_all();
    }
    return succeeded;
}

bool PluginHostApp::WaitForReady(std::chrono::steady_clock::time_point deadline, std::function<bool()> interrupted)
{
    PluginHostGeneration* current;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_state != State::kRunning) {
            return false;
        }
        current = m_components.get();
        ++m_readinessWaiters;
    }
    const auto finish = [this] {
        std::lock_guard<std::mutex> lock(m_mutex);
        --m_readinessWaiters;
        m_condition.notify_all();
    };
    try {
        const bool ready = current->WaitForReady(deadline, [this, &interrupted] {
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                if (m_state != State::kRunning) {
                    return true;
                }
            }
            return interrupted && interrupted();
        });
        finish();
        return ready;
    } catch (...) {
        finish();
        throw;
    }
}

bool PluginHostApp::Stop()
{
    std::shared_ptr<Transition> stopping;
    std::unique_ptr<PluginHostGeneration> closing;
    std::shared_ptr<PluginShutdown> signal;
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        while (m_state == State::kStarting) {
            const auto starting = m_transition;
            m_condition.wait(lock, [&starting] { return starting->completed; });
        }
        if (m_state == State::kStopped && m_cleanupSucceeded) {
            return true;
        }
        if (m_state == State::kStopping) {
            stopping = m_transition;
            m_condition.wait(lock, [&stopping] { return stopping->completed; });
            return stopping->succeeded;
        }
        if (m_stopTransition->completed) {
            try {
                m_stopTransition = std::make_shared<Transition>();
            } catch (...) {
                return false;
            }
        }
        stopping = m_stopTransition;
        m_transition = stopping;
        m_state = State::kStopping;
        m_condition.notify_all();
        m_condition.wait(lock, [this] { return m_readinessWaiters == 0; });
        signal = m_shutdown;
        closing = std::move(m_components);
    }
    signal->Request(m_options.shutdownTimeout);
    const bool clean = closing->Drain();
    if (clean) {
        closing.reset();
    }
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!clean) {
            m_components = std::move(closing);
        }
        m_cleanupSucceeded = clean;
        m_state = State::kStopped;
        stopping->succeeded = clean;
        stopping->completed = true;
        m_condition.notify_all();
    }
    return clean;
}

bool PluginHostApp::RunUntilAskedToQuit()
{
    std::shared_ptr<PluginShutdown> signal;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_state != State::kRunning) {
            return false;
        }
        signal = m_shutdown;
    }
    while (!brpc::IsAskedToQuit() && !signal->WaitForRequest(std::chrono::milliseconds(50))) {
    }
    return !signal->Faulted();
}

std::optional<PluginHostStatus> PluginHostApp::Status() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_state != State::kRunning) {
        return std::nullopt;
    }
    return m_components->Status();
}

std::shared_ptr<PluginShutdown> PluginHostApp::ShutdownSignal() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_shutdown;
}

}  // namespace dcp::plugin
