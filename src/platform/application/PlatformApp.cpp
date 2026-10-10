#include "PlatformApp.h"

#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <exception>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>

#include <brpc/protocol.h>
#include <brpc/server.h>

#include "PlatformGeneration.h"
#include "infra/log/Log.h"

namespace dcp {
struct PlatformApp::Impl
{
    explicit Impl(PlatformOptions value)
        : options(std::move(value))
    {
        ValidatePlatformOptions(options);
    }

    PlatformOptions options;
    mutable std::mutex mutex;
    std::condition_variable condition;
    bool stopping = false;
    bool admissionsClosed = false;  ///< 生命周期锁下的独立准入事实，关闭不代表整代已经排空。
    bool closePending = false;      ///< Close 的锁外借用结束前，Stop 不得转移整代所有权。
    std::uint64_t stopAttempt = 0;
    std::uint64_t completedStopAttempt = 0;
    bool lastStopClean = true;
    std::unique_ptr<PlatformGeneration> runtime;
};

PlatformApp::PlatformApp(PlatformOptions options)
    : m_impl(std::make_unique<Impl>(std::move(options)))
{
}

PlatformApp::~PlatformApp()
{
    if (!Stop()) {
        ERRLOG("Platform析构时仍有借用资源，以失败退出保障阻止提前销毁");
        std::_Exit(2);
    }
}

bool PlatformApp::Start()
{
    std::string error;
    if (Start(error)) {
        return true;
    }
    ERRLOG("Platform 启动失败：%s", error.c_str());
    return false;
}

TaskInvocationClient& PlatformApp::ChildProxy()
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (!m_impl->runtime) {
        throw std::logic_error("当前节点没有子调用代理");
    }
    return m_impl->runtime->ChildProxy();
}

void PlatformApp::Close()
{
    PlatformGeneration* current;
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        if (!m_impl->runtime || m_impl->admissionsClosed) {
            return;
        }
        current = m_impl->runtime.get();
        m_impl->admissionsClosed = true;
        m_impl->closePending = true;
    }
    try {
        // Close 可以同步交付排队任务的完成通知；通知不能在 App 生命周期锁内执行。
        current->CloseAdmissions();
    } catch (...) {
        ERRLOG("Platform 关闭准入异常，Stop 仍将排空已持有资源");
    }
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    m_impl->closePending = false;
    m_impl->condition.notify_all();
}

bool PlatformApp::Start(std::string& error)
{
    static std::once_flag transportConfigured;
    std::call_once(transportConfigured, [] {
        constexpr auto kMaxBodyBytes = 512ULL * 1024 * 1024;
        if (brpc::FLAGS_max_body_size < kMaxBodyBytes) {
            brpc::FLAGS_max_body_size = kMaxBodyBytes;
        }
    });
    std::unique_lock<std::mutex> lock(m_impl->mutex);
    m_impl->condition.wait(lock, [this] { return !m_impl->stopping; });
    error.clear();
    if (m_impl->runtime) {
        if (m_impl->admissionsClosed) {
            error = "Platform 准入已关闭，须先 Stop 排空再启动新一代";
            return false;
        }
        return true;
    }
    auto runtime = std::make_unique<PlatformGeneration>(m_impl->options);
    try {
        runtime->Start();
        m_impl->runtime = std::move(runtime);
        m_impl->admissionsClosed = false;
        return true;
    } catch (const std::exception& failure) {
        error = failure.what();
    } catch (...) {
        error = "Platform 启动发生未知异常";
    }
    if (!runtime->Drain()) {
        m_impl->admissionsClosed = true;
        m_impl->runtime = std::move(runtime);
        error += "；启动回滚未排空，保留本次资源并拒绝重启，请在实际执行退出后重试 Stop";
    }
    return false;
}

bool PlatformApp::Stop()
{
    std::unique_ptr<PlatformGeneration> runtime;
    std::uint64_t attempt;
    {
        std::unique_lock<std::mutex> lock(m_impl->mutex);
        if (m_impl->stopping) {
            // 等待这次 Stop 所见的旧代尝试完成；重启抢先取得锁时也不能关闭新一代。
            const auto currentAttempt = m_impl->stopAttempt;
            m_impl->condition.wait(lock, [this, currentAttempt] {
                return m_impl->completedStopAttempt >= currentAttempt;
            });
            return m_impl->lastStopClean;
        }
        if (!m_impl->runtime) {
            return true;
        }
        m_impl->stopping = true;
        attempt = ++m_impl->stopAttempt;
        m_impl->condition.wait(lock, [this] { return !m_impl->closePending; });
        m_impl->admissionsClosed = true;
        runtime = std::move(m_impl->runtime);
    }
    if (m_impl->options.beforeStopDrain) {
        try {
            m_impl->options.beforeStopDrain();
        } catch (...) {
            WARNLOG("Platform 生命周期观察点异常，继续排空");
        }
    }
    const bool clean = runtime->Drain();
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (clean) {
        runtime.reset();
    } else {
        m_impl->runtime = std::move(runtime);
    }
    m_impl->stopping = false;
    m_impl->completedStopAttempt = attempt;
    m_impl->lastStopClean = clean;
    m_impl->condition.notify_all();
    return clean;
}

bool PlatformApp::RunUntilAskedToQuit()
{
    while (IsRunning() && !brpc::IsAskedToQuit()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    return Stop();
}

bool PlatformApp::IsRunning() const
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    return m_impl->runtime && !m_impl->admissionsClosed;
}

std::string PlatformApp::InstanceId() const
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (m_impl->runtime) {
        return m_impl->runtime->InstanceId();
    }
    return {};
}

std::uint64_t PlatformApp::LocalDispatchCount() const
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (m_impl->runtime) {
        return m_impl->runtime->LocalDispatchCount();
    }
    return 0;
}

bool PlatformApp::IsNodeRegistered(const std::string& endpoint) const
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    const auto& current = m_impl->runtime;
    return current && current->IsNodeRegistered(endpoint);
}

std::size_t PlatformApp::PluginChannelCount() const
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (m_impl->runtime) {
        return m_impl->runtime->PluginChannelCount();
    }
    return 0;
}

std::vector<execution_contract::ExecutionState> PlatformApp::ExecutionStates() const
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (m_impl->runtime) {
        return m_impl->runtime->ExecutionStates();
    }
    return {};
}
}  // namespace dcp
