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
#include "infra/identity/Uuid.h"
#include "infra/log/Log.h"
#include "transport/RpcLimits.h"

namespace dcp {
PlatformApp::PlatformApp(PlatformOptions options)
    : m_options(std::move(options))
{
    ValidatePlatformOptions(m_options);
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
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_runtime) {
        throw std::logic_error("当前节点没有子调用代理");
    }
    return m_runtime->ChildProxy();
}

void PlatformApp::Close()
{
    PlatformGeneration* current;
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        m_condition.wait(lock, [this] { return !m_startAttempt; });
        if (!m_runtime || m_admissionsClosed) {
            return;
        }
        current = m_runtime.get();
        m_admissionsClosed = true;
        m_closePending = true;
    }
    try {
        // Close 可以同步交付排队任务的完成通知；通知不能在 App 生命周期锁内执行。
        current->CloseAdmissions();
    } catch (...) {
        ERRLOG("Platform 关闭准入异常，Stop 仍将排空已持有资源");
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    m_closePending = false;
    m_condition.notify_all();
}

bool PlatformApp::StartAttempt::ReadResult(std::string& error)
{
    if (!failure) {
        return true;
    }
    std::call_once(diagnosticReady, [this] {
        std::string text;
        try {
            std::rethrow_exception(failure);
        } catch (const std::exception& reason) {
            text = reason.what();
        } catch (...) {
            text = "Platform 启动发生未知异常";
        }
        if (rollbackIncomplete) {
            text += "；启动回滚未排空，保留本次资源并拒绝重启，请在实际执行退出后重试 Stop";
        }
        diagnostic = std::move(text);
    });
    error = diagnostic;
    return false;
}

bool PlatformApp::Start(std::string& error)
{
    static std::once_flag transportConfigured;
    std::call_once(transportConfigured, [] { brpc::FLAGS_max_body_size = kMaxRpcMessageBodyBytes; });
    std::shared_ptr<StartAttempt> attempt;
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        m_condition.wait(lock, [this] { return !m_stopping; });
        error.clear();
        if (m_startAttempt) {
            attempt = m_startAttempt;
            m_condition.wait(lock, [this, &attempt] { return m_startAttempt != attempt; });
            lock.unlock();
            return attempt->ReadResult(error);
        }
        if (m_runtime) {
            if (m_admissionsClosed) {
                lock.unlock();
                error = "Platform 准入已关闭，须先 Stop 排空再启动新一代";
                return false;
            }
            return true;
        }
        attempt = std::make_shared<StartAttempt>();
        m_startAttempt = attempt;
    }
    std::unique_ptr<PlatformGeneration> runtime;
    try {
        runtime = std::make_unique<PlatformGeneration>(m_options);
        runtime->Start();
    } catch (...) {
        attempt->failure = std::current_exception();
    }
    if (attempt->failure && runtime) {
        if (runtime->Drain()) {
            runtime.reset();
        }
        attempt->rollbackIncomplete = static_cast<bool>(runtime);
    }
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_runtime = std::move(runtime);
        m_admissionsClosed = attempt->rollbackIncomplete;
        m_startAttempt.reset();
        m_condition.notify_all();
    }
    // 诊断转换与字符串分配可能阻塞或抛出；先发布结果和唤醒，再向调用者写诊断。
    return attempt->ReadResult(error);
}

bool PlatformApp::Stop()
{
    PlatformGeneration* runtime;
    std::shared_ptr<StopAttempt> attempt;
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        m_condition.wait(lock, [this] { return !m_startAttempt; });
        if (m_stopping) {
            // 等待这次 Stop 所见的旧代尝试完成；重启抢先取得锁时也不能关闭新一代。
            attempt = m_stopAttempt;
            m_condition.wait(lock, [&attempt] { return attempt->completed; });
            return attempt->clean;
        }
        if (!m_runtime) {
            return true;
        }
        try {
            attempt = std::make_shared<StopAttempt>();
        } catch (...) {
            return false;
        }
        m_stopAttempt = attempt;
        m_stopping = true;
        m_condition.wait(lock, [this] { return !m_closePending; });
        m_admissionsClosed = true;
        runtime = m_runtime.get();
    }
    if (m_options.beforeStopDrain) {
        try {
            m_options.beforeStopDrain();
        } catch (...) {
            WARNLOG("Platform 生命周期观察点异常，继续排空");
        }
    }
    const bool clean = runtime->Drain();
    if (clean) {
        std::unique_ptr<PlatformGeneration> finished;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            finished = std::move(m_runtime);
        }
        // 能力析构也可能触发查询或通知，必须在 App 生命周期锁外完成。
        finished.reset();
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    m_stopping = false;
    attempt->clean = clean;
    attempt->completed = true;
    m_condition.notify_all();
    return clean;
}

bool PlatformApp::ConfirmPluginExit(std::string_view instanceId)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_runtime && IsValidUuid(instanceId) && m_runtime->ConfirmPluginExit(instanceId);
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
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_runtime && !m_admissionsClosed;
}

std::string PlatformApp::InstanceId() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_runtime) {
        return m_runtime->InstanceId();
    }
    return {};
}
bool PlatformApp::IsNodeRegistered(const std::string& endpoint) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    const auto& current = m_runtime;
    return current && current->IsNodeRegistered(endpoint);
}

std::size_t PlatformApp::PluginChannelCount() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_runtime) {
        return m_runtime->PluginChannelCount();
    }
    return 0;
}

std::vector<execution_contract::ExecutionState> PlatformApp::ExecutionStates() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_runtime) {
        return m_runtime->ExecutionStates();
    }
    return {};
}
}  // namespace dcp
