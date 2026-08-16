/**
 * @file PluginService.cpp
 * @brief Worker Plugin 统一业务入口实现
 */

#include "PluginService.h"

#include <algorithm>
#include <exception>
#include <type_traits>
#include <utility>

#include <bthread/bthread.h>

#include "Log/Log.h"

namespace {

/// 安全调用回调：捕获所有异常并记录日志，绝不向调用方传播
template <typename Callback, typename... Args>
void InvokeCallbackNoThrow(const char* callbackName, Callback&& callback, Args&&... args)
{
    try {
        if constexpr (std::is_constructible_v<bool, std::decay_t<Callback>>) {
            if (!static_cast<bool>(callback)) {
                return;
            }
        }
        std::forward<Callback>(callback)(std::forward<Args>(args)...);
    } catch (const std::exception& error) {
        ERRLOG("回调 [%s] 抛出异常: %s", callbackName, error.what());
    } catch (...) {
        ERRLOG("回调 [%s] 抛出未知异常", callbackName);
    }
}

}  // namespace

namespace dcp {

PluginService::PluginService(PluginServiceOptions options, PluginDirectory& directory, PluginClient& client)
    : m_options(std::move(options)), m_directory(directory), m_client(client)
{
}

PluginService::~PluginService()
{
    Stop();
}

bool PluginService::Start()
{
    PluginServiceState expected = PluginServiceState::kCreated;
    if (!m_state.compare_exchange_strong(expected, PluginServiceState::kRunning)) {
        return m_state.load() == PluginServiceState::kRunning;
    }
    if (bthread_start_background(&m_healthThread, nullptr, HealthRoutine, this) != 0) {
        m_state.store(PluginServiceState::kCreated);
        return false;
    }
    return true;
}

void PluginService::Stop()
{
    PluginServiceState expected = PluginServiceState::kRunning;
    if (!m_state.compare_exchange_strong(expected, PluginServiceState::kStopping)) {
        return;
    }
    {
        std::lock_guard<bthread::Mutex> lock(m_waitMutex);
        m_waitCondition.notify_all();
    }
    if (m_healthThread != 0) {
        bthread_join(m_healthThread, nullptr);
        m_healthThread = 0;
    }
    auto removed = m_directory.Clear(worker::PluginRemovalReason::kWorkerStopping);
    m_client.ClearChannels();
    for (const auto& removedInstance : removed) {
        HandleRemoval(removedInstance);
    }
    m_state.store(PluginServiceState::kStopped);
}

RegisterResult PluginService::Register(const worker::RegisterPluginCommand& command)
{
    ExpireLeases();
    HandshakeResult handshakeResult = m_client.Handshake(command);
    if (!handshakeResult.succeeded) {
        return {RegisterStatus::kInvalid, "Handshake 失败: " + handshakeResult.errorMessage, {}};
    }

    return ReplaceVerified(command);
}

RegisterResult PluginService::ReplaceVerified(const worker::RegisterPluginCommand& command)
{
    ExpireLeases();
    RegisterResult result = m_directory.ReplaceVerified(command);
    if (result.replaced.has_value()) {
        HandleRemoval(*result.replaced);
    }
    if (result.IsChanged()) {
        NotifyAlgorithmsChanged();
    }
    return result;
}

bool PluginService::Touch(const worker::RuntimeToken& token)
{
    ExpireLeases();
    return m_directory.Touch(token);
}

bool PluginService::Renew(std::string_view instanceId)
{
    ExpireLeases();
    return m_directory.Renew(instanceId);
}

bool PluginService::Unregister(std::string_view instanceId)
{
    ExpireLeases();
    auto removed = m_directory.Unregister(instanceId, worker::PluginRemovalReason::kExplicitUnregister);
    if (!removed.has_value()) {
        return false;
    }
    m_client.RemoveChannel(removed->instance.rpcEndpoint);
    HandleRemoval(*removed);
    NotifyAlgorithmsChanged();
    return true;
}

PluginCalculationResult PluginService::Calculate(const worker::PluginTarget& target, std::string_view payloadJson)
{
    PluginCalculationResult result = m_client.Calculate(target, payloadJson);
    if (result.status == PluginRpcStatus::kSucceeded) {
        m_directory.RecordHealthSuccess({target.rpcEndpoint, target.instanceId});
    } else if (result.status == PluginRpcStatus::kTransportFailure) {
        auto removed = m_directory.Remove({target.rpcEndpoint, target.instanceId},
                                          worker::PluginRemovalReason::kCalculateTransportFailed);
        if (removed.has_value()) {
            m_client.RemoveChannel(removed->instance.rpcEndpoint);
            HandleRemoval(*removed);
            NotifyAlgorithmsChanged();
        }
    }
    return result;
}

PluginStartResult PluginService::StartExecution(const worker::PluginTarget& target, std::string_view executionId,
                                                std::string_view payloadJson)
{
    PluginStartResult result = m_client.Start(target, executionId, payloadJson);
    if (result.rpcSucceeded) {
        m_directory.RecordHealthSuccess({target.rpcEndpoint, target.instanceId});
    }
    return result;
}

PluginQueryResult PluginService::GetExecution(const worker::PluginTarget& target, std::string_view executionId)
{
    PluginQueryResult result = m_client.Query(target, executionId);
    if (result.rpcSucceeded) {
        m_directory.RecordHealthSuccess({target.rpcEndpoint, target.instanceId});
    }
    return result;
}

std::optional<worker::PluginTarget> PluginService::Select(std::string_view routeKey)
{
    ExpireLeases();
    return m_directory.Select(routeKey);
}

std::optional<worker::PluginInstance> PluginService::SelectInstance(std::string_view routeKey)
{
    ExpireLeases();
    return m_directory.SelectInstance(routeKey);
}

worker::PluginProjection PluginService::CaptureProjection()
{
    ExpireLeases();
    return m_directory.Capture();
}

std::optional<worker::PluginRemoved> PluginService::Evict(const worker::RuntimeToken& expected,
                                                          worker::PluginRemovalReason reason)
{
    auto removed = m_directory.Evict(expected, reason);
    if (removed.has_value()) {
        m_client.RemoveChannel(removed->instance.rpcEndpoint);
        HandleRemoval(*removed);
        NotifyAlgorithmsChanged();
    }
    return removed;
}

PluginServiceState PluginService::GetState() const
{
    return m_state.load();
}

std::size_t PluginService::PluginCount()
{
    ExpireLeases();
    return m_directory.Count();
}

void* PluginService::HealthRoutine(void* arg)
{
    static_cast<PluginService*>(arg)->RunHealthLoop();
    return nullptr;
}

void PluginService::RunHealthLoop()
{
    const auto cleanupInterval = std::max(std::chrono::milliseconds(1), m_options.leaseCleanupInterval);
    const auto probeInterval = std::max(std::chrono::milliseconds(1), m_options.probeInterval);
    auto nextCleanupAt = std::chrono::steady_clock::now() + cleanupInterval;
    auto nextProbeAt = std::chrono::steady_clock::now() + probeInterval;

    while (m_state.load() == PluginServiceState::kRunning) {
        const auto nextWakeAt = std::min(nextCleanupAt, nextProbeAt);
        const auto nowBeforeWait = std::chrono::steady_clock::now();
        const auto waitTime = nextWakeAt > nowBeforeWait ? nextWakeAt - nowBeforeWait : std::chrono::milliseconds(1);
        {
            std::unique_lock<bthread::Mutex> lock(m_waitMutex);
            m_waitCondition.wait_for(
                lock,
                std::max<std::int64_t>(1, std::chrono::duration_cast<std::chrono::microseconds>(waitTime).count()));
        }
        if (m_state.load() != PluginServiceState::kRunning) {
            break;
        }

        const auto now = std::chrono::steady_clock::now();
        if (now >= nextCleanupAt) {
            ExpireLeases();
            nextCleanupAt = now + cleanupInterval;
        }
        if (now >= nextProbeAt) {
            ProbeOnce();
            nextProbeAt = now + probeInterval;
        }
    }
}

void PluginService::ExpireLeases()
{
    HandleRemovals(m_directory.Expire());
}

void PluginService::ProbeOnce()
{
    const auto targets = m_directory.HealthTargets();
    for (const auto& token : targets) {
        if (m_state.load() != PluginServiceState::kRunning) {
            break;
        }
        ProbeTarget(token);
    }
}

void PluginService::ProbeTarget(const worker::RuntimeToken& token)
{
    const bool healthy = m_client.Healthy(token);
    if (healthy) {
        m_directory.RecordHealthSuccess(token);
        return;
    }
    auto removed = m_directory.RecordHealthFailure(token, m_options.failureThreshold);
    if (removed.has_value()) {
        m_client.RemoveChannel(removed->instance.rpcEndpoint);
        HandleRemoval(*removed);
        NotifyAlgorithmsChanged();
    }
}

void PluginService::HandleRemovals(const std::vector<worker::PluginRemoved>& removed)
{
    if (removed.empty()) {
        return;
    }
    for (const auto& entry : removed) {
        m_client.RemoveChannel(entry.instance.rpcEndpoint);
        HandleRemoval(entry);
    }
    NotifyAlgorithmsChanged();
}

void PluginService::HandleRemoval(const worker::PluginRemoved& removed)
{
    // 回调在构造期固定（m_options 不可变），无需锁保护
    InvokeCallbackNoThrow("PluginRemoved", m_options.removedCallback, removed);
}

void PluginService::NotifyAlgorithmsChanged()
{
    InvokeCallbackNoThrow("AlgorithmsChanged", m_options.algorithmsChangedCallback);
}

}  // namespace dcp
