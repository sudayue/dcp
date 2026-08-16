/**
 * @file PluginService.cpp
 * @brief Worker Plugin 目录与同步计算业务入口实现
 */

#include "PluginService.h"

#include <algorithm>
#include <exception>
#include <type_traits>
#include <utility>

#include <bthread/bthread.h>

#include "Log/Log.h"

namespace dcp {
namespace {

template <typename TCallback, typename... TArgs>
void InvokeNoThrow(const char* name, TCallback&& callback, TArgs&&... args)
{
    try {
        if constexpr (std::is_constructible_v<bool, std::decay_t<TCallback>>) {
            if (!static_cast<bool>(callback)) {
                return;
            }
        }
        std::forward<TCallback>(callback)(std::forward<TArgs>(args)...);
    } catch (const std::exception& error) {
        ERRLOG("回调 [%s] 抛出异常: %s", name, error.what());
    } catch (...) {
        ERRLOG("回调 [%s] 抛出未知异常", name);
    }
}

}  // namespace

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
    if (bthread_start_background(&m_expiryThread, nullptr, ExpiryRoutine, this) != 0) {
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
    m_waitCondition.notify_all();
    if (m_expiryThread != 0) {
        bthread_join(m_expiryThread, nullptr);
        m_expiryThread = 0;
    }
    const auto removed = m_directory.Clear(worker::PluginRemovalReason::kWorkerStopping);
    m_client.ClearChannels();
    HandleRemovals(removed);
    m_state.store(PluginServiceState::kStopped);
}

RegisterResult PluginService::EnrichLegacyMetadata(const worker::RegisterPluginCommand& command)
{
    ExpireHeartbeats();
    const RegisterResult result = m_directory.EnrichLegacyMetadata(command);
    if (result.IsChanged()) {
        NotifyAlgorithmsChanged();
    }
    return result;
}

RegisterResult PluginService::ReplaceVerified(const worker::RegisterPluginCommand& command)
{
    ExpireHeartbeats();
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
    ExpireHeartbeats();
    return m_directory.Touch(token);
}

PluginCalculationResult PluginService::Calculate(const worker::PluginTarget& target, std::string_view payloadJson)
{
    PluginCalculationResult result = m_client.Calculate(target, payloadJson);
    if (result.status == PluginRpcStatus::kTransportFailure) {
        const auto removed = m_directory.Remove({target.rpcEndpoint, target.instanceId},
                                                worker::PluginRemovalReason::kCalculateTransportFailed);
        if (removed.has_value()) {
            m_client.RemoveChannel(removed->instance.rpcEndpoint);
            HandleRemoval(*removed);
            NotifyAlgorithmsChanged();
        }
    }
    return result;
}

std::optional<worker::PluginTarget> PluginService::Select(std::string_view routeKey)
{
    ExpireHeartbeats();
    return m_directory.Select(routeKey);
}

std::optional<worker::PluginInstance> PluginService::SelectInstance(std::string_view routeKey)
{
    ExpireHeartbeats();
    return m_directory.SelectInstance(routeKey);
}

worker::PluginProjection PluginService::CaptureProjection()
{
    ExpireHeartbeats();
    return m_directory.Capture();
}

std::optional<worker::PluginRemoved> PluginService::Evict(const worker::RuntimeToken& expected,
                                                          worker::PluginRemovalReason reason)
{
    const auto removed = m_directory.Evict(expected, reason);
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
    ExpireHeartbeats();
    return m_directory.Count();
}

void* PluginService::ExpiryRoutine(void* argument)
{
    static_cast<PluginService*>(argument)->RunExpiryLoop();
    return nullptr;
}

void PluginService::RunExpiryLoop()
{
    const auto interval = std::max(std::chrono::milliseconds(1), m_options.expirySweepInterval);
    while (m_state.load() == PluginServiceState::kRunning) {
        std::unique_lock<bthread::Mutex> lock(m_waitMutex);
        m_waitCondition.wait_for(lock, interval.count() * 1000);
        lock.unlock();
        if (m_state.load() == PluginServiceState::kRunning) {
            ExpireHeartbeats();
        }
    }
}

void PluginService::ExpireHeartbeats()
{
    HandleRemovals(m_directory.Expire());
}

void PluginService::HandleRemoval(const worker::PluginRemoved& removed)
{
    InvokeNoThrow("PluginService.Removed", m_options.removedCallback, removed);
}

void PluginService::HandleRemovals(const std::vector<worker::PluginRemoved>& removed)
{
    if (removed.empty()) {
        return;
    }
    for (const auto& instance : removed) {
        HandleRemoval(instance);
    }
    NotifyAlgorithmsChanged();
}

void PluginService::NotifyAlgorithmsChanged()
{
    InvokeNoThrow("PluginService.AlgorithmsChanged", m_options.algorithmsChangedCallback);
}

}  // namespace dcp
