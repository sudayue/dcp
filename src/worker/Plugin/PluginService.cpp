/**
 * @file PluginService.cpp
 * @brief Worker Plugin 统一业务入口实现
 */

#include "PluginService.h"

#include <algorithm>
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
    HandshakeResult handshakeResult = m_client.Handshake(command);
    if (!handshakeResult.succeeded) {
        return {RegisterStatus::kInvalid, "Handshake 失败: " + handshakeResult.errorMessage, {}};
    }

    RegisterResult result = m_directory.Register(command);
    if (result.IsChanged()) {
        NotifyAlgorithmsChanged();
    }
    return result;
}

bool PluginService::Renew(std::string_view instanceId)
{
    return m_directory.Renew(instanceId);
}

bool PluginService::Unregister(std::string_view instanceId)
{
    auto removed = m_directory.Unregister(instanceId, worker::PluginRemovalReason::kExplicitUnregister);
    if (!removed.has_value()) {
        return false;
    }
    m_client.RemoveChannel(removed->instance.instanceId);
    HandleRemoval(*removed);
    NotifyAlgorithmsChanged();
    return true;
}

PluginCalculationResult PluginService::Calculate(std::string_view routeKey, std::string_view payloadJson)
{
    auto target = m_directory.Select(routeKey);
    if (!target.has_value()) {
        return {PluginRpcStatus::kRejected, {}, "route_key 无可用实例: " + std::string(routeKey)};
    }

    PluginCalculationResult result = m_client.Calculate(*target, payloadJson);
    worker::PluginLeaseToken token;
    auto instance = m_directory.Find(target->instanceId);
    if (instance.has_value()) {
        token = {instance->instanceId, instance->rpcEndpoint, instance->leaseDeadline};
        if (result.status == PluginRpcStatus::kSucceeded) {
            m_directory.RecordHealthSuccess(token);
        }
    }
    return result;
}

PluginStartResult PluginService::StartExecution(const worker::PluginTarget& target,
                                                std::string_view executionId,
                                                std::string_view payloadJson)
{
    PluginStartResult result = m_client.Start(target, executionId, payloadJson);
    if (result.rpcSucceeded) {
        auto instance = m_directory.Find(target.instanceId);
        if (instance.has_value()) {
            m_directory.RecordHealthSuccess({instance->instanceId, instance->rpcEndpoint,
                                             instance->leaseDeadline});
        }
    }
    return result;
}

PluginQueryResult PluginService::GetExecution(const worker::PluginTarget& target,
                                              std::string_view executionId)
{
    PluginQueryResult result = m_client.Query(target, executionId);
    if (result.rpcSucceeded) {
        auto instance = m_directory.Find(target.instanceId);
        if (instance.has_value()) {
            m_directory.RecordHealthSuccess({instance->instanceId, instance->rpcEndpoint,
                                             instance->leaseDeadline});
        }
    }
    return result;
}

std::optional<worker::PluginTarget> PluginService::Select(std::string_view routeKey)
{
    return m_directory.Select(routeKey);
}

worker::PluginProjection PluginService::CaptureProjection()
{
    return m_directory.Capture();
}

std::optional<worker::PluginRemoved> PluginService::Evict(std::string_view instanceId,
                                                          std::string_view /*endpoint*/,
                                                          worker::PluginRemovalReason reason)
{
    auto instance = m_directory.Find(instanceId);
    if (!instance.has_value()) {
        return std::nullopt;
    }
    worker::PluginLeaseToken token{instance->instanceId, instance->rpcEndpoint, instance->leaseDeadline};
    auto removed = m_directory.Evict(token, reason);
    if (removed.has_value()) {
        m_client.RemoveChannel(removed->instance.instanceId);
        HandleRemoval(*removed);
        NotifyAlgorithmsChanged();
    }
    return removed;
}

void PluginService::SetRemovedCallback(std::function<void(const worker::PluginRemoved&)> callback)
{
    std::lock_guard<bthread::Mutex> lock(m_callbackMutex);
    m_removedCallback = std::move(callback);
}

void PluginService::SetAlgorithmsChangedCallback(std::function<void()> callback)
{
    std::lock_guard<bthread::Mutex> lock(m_callbackMutex);
    m_algorithmsChangedCallback = std::move(callback);
}

PluginServiceState PluginService::GetState() const
{
    return m_state.load();
}

std::size_t PluginService::PluginCount() const
{
    return m_directory.Count();
}

std::optional<std::string> PluginService::FindRouteKeyByFunction(std::string_view function) const
{
    return m_directory.FindRouteKeyByFunction(function);
}

std::optional<std::string> PluginService::ResolveModelRouteKey(std::int64_t pluginId) const
{
    return m_directory.ResolveModelRouteKey(pluginId);
}

void* PluginService::HealthRoutine(void* arg)
{
    static_cast<PluginService*>(arg)->RunHealthLoop();
    return nullptr;
}

void PluginService::RunHealthLoop()
{
    auto nextProbeAt = std::chrono::steady_clock::now() + m_options.probeInterval;
    constexpr auto kLeaseCleanupInterval = std::chrono::seconds(1);

    while (m_state.load() == PluginServiceState::kRunning) {
        {
            std::unique_lock<bthread::Mutex> lock(m_waitMutex);
            m_waitCondition.wait_for(lock, 1000000);
        }
        if (m_state.load() != PluginServiceState::kRunning) {
            break;
        }
        const auto now = std::chrono::steady_clock::now();
        if (now >= nextProbeAt) {
            ProbeOnce();
            nextProbeAt = now + m_options.probeInterval;
        }
    }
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

void PluginService::ProbeTarget(const worker::PluginLeaseToken& token)
{
    const bool healthy = m_client.Healthy(token);
    if (healthy) {
        m_directory.RecordHealthSuccess(token);
        return;
    }
    auto removed = m_directory.RecordHealthFailure(token, m_options.failureThreshold);
    if (removed.has_value()) {
        m_client.RemoveChannel(removed->instance.instanceId);
        HandleRemoval(*removed);
        NotifyAlgorithmsChanged();
    }
}

void PluginService::HandleRemoval(const worker::PluginRemoved& removed)
{
    std::function<void(const worker::PluginRemoved&)> callback;
    {
        std::lock_guard<bthread::Mutex> lock(m_callbackMutex);
        callback = m_removedCallback;
    }
    if (callback) {
        InvokeCallbackNoThrow("PluginRemoved", callback, removed);
    }
}

void PluginService::NotifyAlgorithmsChanged()
{
    std::function<void()> callback;
    {
        std::lock_guard<bthread::Mutex> lock(m_callbackMutex);
        callback = m_algorithmsChangedCallback;
    }
    if (callback) {
        InvokeCallbackNoThrow("AlgorithmsChanged", callback);
    }
}

}  // namespace dcp
