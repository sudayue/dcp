/**
 * @file PluginRuntimeDirectory.cpp
 * @brief Worker 实时 Plugin 实例目录实现
 */

#include "PluginRuntimeDirectory.h"

#include <utility>

namespace dcp {

PluginRuntimeDirectory::PluginRuntimeDirectory(PluginRegistryOptions registryOptions,
                                               PluginChannelPoolOptions channelOptions)
    : m_registry(std::move(registryOptions)), m_channelPool(std::move(channelOptions))
{
}

PluginRegistrationResult PluginRuntimeDirectory::Register(const PluginRegistrationClaim& claim)
{
    PluginRegistrationResult result;
    {
        std::lock_guard<bthread::Mutex> lock(m_projectionMutex);
        result = m_registry.Register(claim);
        if (result.status == PluginRegistrationStatus::kRegistered || !result.removedExpiredRoutes.empty()) {
            ++m_sourceGeneration;
        }
    }
    for (const auto& expiredRoute : result.removedExpiredRoutes) {
        CompleteRemoval(expiredRoute, PluginRemovalReason::kLeaseExpired);
    }
    return result;
}

bool PluginRuntimeDirectory::Renew(const std::string& routeKey, const std::string& instanceId,
                                   std::chrono::milliseconds leaseTtl)
{
    return m_registry.Renew(routeKey, instanceId, leaseTtl);
}

bool PluginRuntimeDirectory::Unregister(const std::string& routeKey, const std::string& instanceId)
{
    std::optional<PluginRoute> removedRoute;
    {
        std::lock_guard<bthread::Mutex> lock(m_projectionMutex);
        removedRoute = m_registry.Unregister(routeKey, instanceId);
        if (removedRoute.has_value()) {
            ++m_sourceGeneration;
        }
    }
    if (!removedRoute.has_value()) {
        return false;
    }
    CompleteRemoval(*removedRoute, PluginRemovalReason::kExplicitUnregister);
    return true;
}

bool PluginRuntimeDirectory::Evict(const PluginInstanceSnapshot& instanceSnapshot, PluginRemovalReason reason)
{
    std::optional<PluginRoute> removedRoute;
    {
        std::lock_guard<bthread::Mutex> lock(m_projectionMutex);
        removedRoute = m_registry.CompareAndEvict(instanceSnapshot);
        if (removedRoute.has_value()) {
            ++m_sourceGeneration;
        }
    }
    if (!removedRoute.has_value()) {
        return false;
    }
    CompleteRemoval(*removedRoute, reason);
    return true;
}

std::optional<PluginRoute> PluginRuntimeDirectory::RecordHealthFailure(const PluginInstanceSnapshot& instanceSnapshot,
                                                                       std::uint32_t threshold)
{
    std::optional<PluginRoute> removedRoute;
    {
        std::lock_guard<bthread::Mutex> lock(m_projectionMutex);
        removedRoute = m_registry.RecordHealthFailure(instanceSnapshot, threshold);
        if (removedRoute.has_value()) {
            ++m_sourceGeneration;
        }
    }
    if (removedRoute.has_value()) {
        CompleteRemoval(*removedRoute, PluginRemovalReason::kHealthCheckFailed);
    }
    return removedRoute;
}

bool PluginRuntimeDirectory::RecordHealthSuccess(const PluginInstanceSnapshot& instanceSnapshot)
{
    return m_registry.RecordHealthSuccess(instanceSnapshot);
}

std::vector<PluginRoute> PluginRuntimeDirectory::RemoveExpired()
{
    std::vector<PluginRoute> expiredRoutes;
    {
        std::lock_guard<bthread::Mutex> lock(m_projectionMutex);
        expiredRoutes = m_registry.TakeExpiredRoutes();
        if (!expiredRoutes.empty()) {
            ++m_sourceGeneration;
        }
    }
    for (const auto& route : expiredRoutes) {
        CompleteRemoval(route, PluginRemovalReason::kLeaseExpired);
    }
    return expiredRoutes;
}

std::optional<PluginRoute> PluginRuntimeDirectory::FindRoute(const std::string& routeKey) const
{
    return m_registry.FindRoute(routeKey);
}

std::optional<PluginRoute> PluginRuntimeDirectory::FindInstance(const std::string& instanceId) const
{
    return m_registry.FindInstance(instanceId);
}

std::optional<PluginRoute> PluginRuntimeDirectory::SelectByRouteKey(const std::string& routeKey)
{
    return m_registry.SelectByRouteKey(routeKey);
}

std::optional<std::string> PluginRuntimeDirectory::FindRouteKeyByFunction(const std::string& function) const
{
    return m_registry.FindRouteKeyByFunction(function);
}

std::optional<std::string> PluginRuntimeDirectory::ResolveModelRouteKey(std::int64_t pluginId) const
{
    return m_registry.ResolveModelRouteKey(pluginId);
}

std::vector<PluginRoute> PluginRuntimeDirectory::ListAll() const
{
    return m_registry.ListAll();
}

PluginDirectorySnapshot PluginRuntimeDirectory::RefreshAndCaptureSnapshot()
{
    PluginRegistryRefreshResult refreshResult;
    PluginDirectorySnapshot snapshot;
    {
        std::lock_guard<bthread::Mutex> lock(m_projectionMutex);
        refreshResult = m_registry.RefreshRoutes();
        if (!refreshResult.expiredRoutes.empty()) {
            ++m_sourceGeneration;
        }
        snapshot = {m_sourceGeneration, std::move(refreshResult.liveRoutes)};
    }
    for (const auto& route : refreshResult.expiredRoutes) {
        CompleteRemoval(route, PluginRemovalReason::kLeaseExpired);
    }
    return snapshot;
}

std::size_t PluginRuntimeDirectory::Count() const
{
    return m_registry.Count();
}

std::shared_ptr<PluginChannelEntry> PluginRuntimeDirectory::GetOrCreateChannel(const PluginRoute& route)
{
    return m_channelPool.GetOrCreate(route);
}

std::size_t PluginRuntimeDirectory::ChannelCount() const
{
    return m_channelPool.Count();
}

void PluginRuntimeDirectory::Clear()
{
    {
        std::lock_guard<bthread::Mutex> lock(m_projectionMutex);
        if (m_registry.Count() > 0) {
            m_registry.Clear();
            ++m_sourceGeneration;
        }
    }
    m_channelPool.Clear();
}

void PluginRuntimeDirectory::SetRemovedCallback(RemovedCallback callback)
{
    std::lock_guard<bthread::Mutex> lock(m_callbackMutex);
    m_removedCallback = std::move(callback);
}

void PluginRuntimeDirectory::CompleteRemoval(const PluginRoute& route, PluginRemovalReason reason)
{
    m_channelPool.Remove(route);
    RemovedCallback callback;
    {
        std::lock_guard<bthread::Mutex> lock(m_callbackMutex);
        callback = m_removedCallback;
    }
    if (callback) {
        callback({route, reason});
    }
}

}  // namespace dcp
