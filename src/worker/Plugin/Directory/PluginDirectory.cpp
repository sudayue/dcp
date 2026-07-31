/**
 * @file PluginDirectory.cpp
 * @brief Worker 实时 Plugin 实例目录实现
 */

#include "PluginDirectory.h"

#include <utility>

#include "Util/Callback.h"

namespace dcp {

PluginDirectory::PluginDirectory(PluginRegistryOptions registryOptions) : m_registry(std::move(registryOptions)) {}

PluginRegistrationResult PluginDirectory::Register(const PluginRegistrationClaim& claim)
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

bool PluginDirectory::Renew(const std::string& routeKey, const std::string& instanceId,
                            std::chrono::milliseconds leaseTtl)
{
    return m_registry.Renew(routeKey, instanceId, leaseTtl);
}

bool PluginDirectory::Unregister(const std::string& routeKey, const std::string& instanceId)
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

bool PluginDirectory::Evict(const PluginInstanceSnapshot& instanceSnapshot, PluginRemovalReason reason)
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

std::optional<PluginRoute> PluginDirectory::RecordHealthFailure(const PluginInstanceSnapshot& instanceSnapshot,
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

bool PluginDirectory::RecordHealthSuccess(const PluginInstanceSnapshot& instanceSnapshot)
{
    return m_registry.RecordHealthSuccess(instanceSnapshot);
}

std::vector<PluginRoute> PluginDirectory::RemoveExpired()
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

std::optional<PluginRoute> PluginDirectory::FindRoute(const std::string& routeKey) const
{
    return m_registry.FindRoute(routeKey);
}

std::optional<PluginRoute> PluginDirectory::FindInstance(const std::string& instanceId) const
{
    return m_registry.FindInstance(instanceId);
}

std::optional<PluginRoute> PluginDirectory::SelectByRouteKey(const std::string& routeKey)
{
    return m_registry.SelectByRouteKey(routeKey);
}

std::optional<std::string> PluginDirectory::FindRouteKeyByFunction(const std::string& function) const
{
    return m_registry.FindRouteKeyByFunction(function);
}

std::optional<std::string> PluginDirectory::ResolveModelRouteKey(std::int64_t pluginId) const
{
    return m_registry.ResolveModelRouteKey(pluginId);
}

std::vector<PluginRoute> PluginDirectory::ListAll() const
{
    return m_registry.ListAll();
}

PluginDirectorySnapshot PluginDirectory::RefreshAndCaptureSnapshot()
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

std::size_t PluginDirectory::Count() const
{
    return m_registry.Count();
}

void PluginDirectory::Clear()
{
    {
        std::lock_guard<bthread::Mutex> lock(m_projectionMutex);
        if (m_registry.Count() > 0) {
            m_registry.Clear();
            ++m_sourceGeneration;
        }
    }
}

void PluginDirectory::SetRemovedCallback(RemovedCallback callback)
{
    std::lock_guard<bthread::Mutex> lock(m_callbackMutex);
    m_removedCallback = std::move(callback);
}

void PluginDirectory::CompleteRemoval(const PluginRoute& route, PluginRemovalReason reason)
{
    RemovedCallback callback;
    {
        std::lock_guard<bthread::Mutex> lock(m_callbackMutex);
        callback = m_removedCallback;
    }
    InvokeCallbackNoThrow("PluginDirectory.Removed", callback, PluginRemovedEvent{route, reason});
}

}  // namespace dcp
