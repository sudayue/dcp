/**
 * @file PluginRegistry.cpp
 * @brief Worker 侧多实例插件路由表实现
 */

#include "PluginRegistry.h"

#include <algorithm>
#include <utility>

#include <nlohmann/json.hpp>

#include "Log/Log.h"
#include "Plugin/PluginKind.h"
#include "Protocol/ProtocolValidation.h"

namespace dcp {

namespace {

std::optional<std::string> ValidateAndNormalizeClaim(const PluginRegistrationClaim& claim,
                                                     PluginRegistrationClaim* normalizedClaim)
{
    *normalizedClaim = claim;
    if (!IsValidRouteKey(normalizedClaim->routeKey)) {
        return "route_key 无效";
    }
    if (normalizedClaim->pluginType.empty()) {
        return "缺少插件描述符类型";
    }

    const std::optional<PluginKind> pluginKind = ParsePluginKind(normalizedClaim->pluginType);
    if (!pluginKind.has_value()) {
        return "插件类型无效";
    }
    if (*pluginKind == PluginKind::kHost) {
        if (normalizedClaim->pluginId <= 0 || !normalizedClaim->modelInfo.empty() ||
            normalizedClaim->routeKey != "host/" + std::to_string(normalizedClaim->pluginId)) {
            return "Host 插件必须声明正数 plugin_id、规范 route 且不能携带模型描述";
        }
        return std::nullopt;
    }

    if (normalizedClaim->pluginId <= 0 || normalizedClaim->modelInfo.empty()) {
        return "模型插件缺少正数 plugin_id 或模型描述";
    }
    if (normalizedClaim->routeKey != "model/" + std::to_string(normalizedClaim->pluginId)) {
        return "模型插件 route_key 与 plugin_id 不一致";
    }
    const nlohmann::json modelInfo = nlohmann::json::parse(normalizedClaim->modelInfo, nullptr, false);
    if (modelInfo.is_discarded() || !modelInfo.is_object()) {
        return "模型描述必须是 JSON object";
    }
    return std::nullopt;
}

void EraseInstanceId(std::vector<std::string>* instanceIds, const std::string& instanceId)
{
    instanceIds->erase(std::remove(instanceIds->begin(), instanceIds->end(), instanceId), instanceIds->end());
}

}  // namespace

PluginRegistry::PluginRegistry(PluginRegistryOptions options) : m_options(std::move(options))
{
    if (!m_options.clockNow) {
        m_options.clockNow = []() { return std::chrono::steady_clock::now(); };
    }
}

PluginInstanceSnapshot PluginRoute::Snapshot() const
{
    return {routeKey, instanceId, advertisedEndpoint, leaseExpiresAt};
}

bool PluginRegistrationResult::IsSuccess() const
{
    return status == PluginRegistrationStatus::kRegistered || status == PluginRegistrationStatus::kIdempotent;
}

bool PluginRegistrationResult::IsChanged() const
{
    return status == PluginRegistrationStatus::kRegistered;
}

PluginRegistrationResult PluginRegistry::Register(const PluginRegistrationClaim& claim)
{
    if (claim.routeKey.empty() || claim.instanceId.empty() || claim.advertisedEndpoint.empty() || claim.port <= 0 ||
        claim.port > 65535) {
        return {PluginRegistrationStatus::kInvalid, {}, "插件注册声明不完整", {}};
    }

    PluginRegistrationClaim normalizedClaim;
    const std::optional<std::string> validationError = ValidateAndNormalizeClaim(claim, &normalizedClaim);
    if (validationError.has_value()) {
        return {PluginRegistrationStatus::kInvalid, {}, *validationError, {}};
    }

    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto now = m_options.clockNow();
    std::vector<PluginRoute> removedExpiredRoutes;
    for (auto instanceIterator = m_instances.begin(); instanceIterator != m_instances.end();) {
        if (instanceIterator->second.leaseExpiresAt > now) {
            ++instanceIterator;
            continue;
        }
        removedExpiredRoutes.push_back(instanceIterator->second);
        RemoveRouteIndex(instanceIterator->second);
        instanceIterator = m_instances.erase(instanceIterator);
    }
    if (!removedExpiredRoutes.empty()) {
        RebuildCompatibilityIndexes(now);
    }
    auto existingIterator = m_instances.find(normalizedClaim.instanceId);
    if (existingIterator != m_instances.end()) {
        if (!IsSameClaim(existingIterator->second, normalizedClaim)) {
            return {PluginRegistrationStatus::kConflict, existingIterator->second, "instance_id 已被其他插件实例使用",
                    std::move(removedExpiredRoutes)};
        }
        existingIterator->second.leaseExpiresAt = now + normalizedClaim.leaseTtl;
        existingIterator->second.consecutiveHealthFailures = 0;
        return {PluginRegistrationStatus::kIdempotent, existingIterator->second, "幂等重复注册",
                std::move(removedExpiredRoutes)};
    }

    if (HasStableDescriptorConflict(normalizedClaim)) {
        return {PluginRegistrationStatus::kConflict,
                {},
                "同一 route_key 的实例描述不一致",
                std::move(removedExpiredRoutes)};
    }
    for (const auto& capability : normalizedClaim.functions) {
        const auto capabilityIterator = m_funcToRoute.find(capability);
        if (capabilityIterator != m_funcToRoute.end() && capabilityIterator->second != normalizedClaim.routeKey) {
            return {PluginRegistrationStatus::kConflict,
                    {},
                    "capability 已被其他 route_key 占用",
                    std::move(removedExpiredRoutes)};
        }
    }
    if (normalizedClaim.pluginId >= 0) {
        const auto modelIterator = m_pluginIdToRoute.find(normalizedClaim.pluginId);
        if (modelIterator != m_pluginIdToRoute.end() && modelIterator->second != normalizedClaim.routeKey) {
            return {
                PluginRegistrationStatus::kConflict, {}, "plugin_id 已被其他插件占用", std::move(removedExpiredRoutes)};
        }
    }

    PluginRoute route;
    route.routeKey = normalizedClaim.routeKey;
    route.instanceId = normalizedClaim.instanceId;
    route.advertisedEndpoint = normalizedClaim.advertisedEndpoint;
    route.pluginVersion = normalizedClaim.pluginVersion;
    route.pluginType = normalizedClaim.pluginType;
    route.metadataDigest = normalizedClaim.metadataDigest;
    route.modelInfo = normalizedClaim.modelInfo;
    route.protocolVersion = normalizedClaim.protocolVersion;
    route.port = normalizedClaim.port;
    route.pluginId = normalizedClaim.pluginId;
    route.functions = normalizedClaim.functions;
    route.leaseExpiresAt = now + normalizedClaim.leaseTtl;

    m_instances.emplace(route.instanceId, route);
    AddRouteIndex(route);
    RebuildCompatibilityIndexes(now);
    INFOLOG("Plugin 实例已注册: route_key=%s instance_id=%s endpoint=%s", route.routeKey.c_str(),
            route.instanceId.c_str(), route.advertisedEndpoint.c_str());
    return {PluginRegistrationStatus::kRegistered, std::move(route), "注册成功", std::move(removedExpiredRoutes)};
}

std::optional<PluginRoute> PluginRegistry::Unregister(const std::string& routeKey, const std::string& instanceId)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto instanceIterator = m_instances.find(instanceId);
    if (instanceIterator == m_instances.end() || instanceIterator->second.routeKey != routeKey) {
        return std::nullopt;
    }
    PluginRoute removedRoute = instanceIterator->second;
    RemoveRouteIndex(removedRoute);
    m_instances.erase(instanceIterator);
    RebuildCompatibilityIndexes(m_options.clockNow());
    return removedRoute;
}

std::optional<PluginRoute> PluginRegistry::CompareAndEvict(const PluginInstanceSnapshot& instanceSnapshot)
{
    return RemoveIfMatches(instanceSnapshot);
}

bool PluginRegistry::Renew(const std::string& routeKey, const std::string& instanceId,
                           std::chrono::milliseconds leaseTtl)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto instanceIterator = m_instances.find(instanceId);
    const auto now = m_options.clockNow();
    if (instanceIterator == m_instances.end() || instanceIterator->second.routeKey != routeKey ||
        instanceIterator->second.leaseExpiresAt <= now) {
        return false;
    }
    instanceIterator->second.leaseExpiresAt = now + leaseTtl;
    return true;
}

std::optional<PluginRoute> PluginRegistry::RecordHealthFailure(const PluginInstanceSnapshot& instanceSnapshot,
                                                               std::uint32_t threshold)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto instanceIterator = m_instances.find(instanceSnapshot.instanceId);
    if (instanceIterator == m_instances.end() || !IsSameSnapshot(instanceIterator->second, instanceSnapshot)) {
        return std::nullopt;
    }
    ++instanceIterator->second.consecutiveHealthFailures;
    if (instanceIterator->second.consecutiveHealthFailures < std::max<std::uint32_t>(1, threshold)) {
        return std::nullopt;
    }

    PluginRoute removedRoute = instanceIterator->second;
    RemoveRouteIndex(removedRoute);
    m_instances.erase(instanceIterator);
    RebuildCompatibilityIndexes(m_options.clockNow());
    return removedRoute;
}

bool PluginRegistry::RecordHealthSuccess(const PluginInstanceSnapshot& instanceSnapshot)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto instanceIterator = m_instances.find(instanceSnapshot.instanceId);
    if (instanceIterator == m_instances.end() || !IsSameSnapshot(instanceIterator->second, instanceSnapshot)) {
        return false;
    }
    instanceIterator->second.consecutiveHealthFailures = 0;
    return true;
}

std::vector<PluginRoute> PluginRegistry::TakeExpiredRoutes()
{
    return RefreshRoutes().expiredRoutes;
}

PluginRegistryRefreshResult PluginRegistry::RefreshRoutes()
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto now = m_options.clockNow();
    PluginRegistryRefreshResult result;
    for (auto instanceIterator = m_instances.begin(); instanceIterator != m_instances.end();) {
        if (instanceIterator->second.leaseExpiresAt > now) {
            ++instanceIterator;
            continue;
        }
        result.expiredRoutes.push_back(instanceIterator->second);
        RemoveRouteIndex(instanceIterator->second);
        instanceIterator = m_instances.erase(instanceIterator);
    }
    if (!result.expiredRoutes.empty()) {
        RebuildCompatibilityIndexes(now);
    }
    result.liveRoutes.reserve(m_instances.size());
    for (const auto& instanceEntry : m_instances) {
        result.liveRoutes.push_back(instanceEntry.second);
    }
    return result;
}

std::optional<PluginRoute> PluginRegistry::FindRoute(const std::string& routeKey) const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto routeIterator = m_routeInstances.find(routeKey);
    if (routeIterator == m_routeInstances.end()) {
        return std::nullopt;
    }
    const auto now = m_options.clockNow();
    for (const auto& instanceId : routeIterator->second) {
        const auto instanceIterator = m_instances.find(instanceId);
        if (instanceIterator != m_instances.end() && instanceIterator->second.leaseExpiresAt > now) {
            return instanceIterator->second;
        }
    }
    return std::nullopt;
}

std::optional<PluginRoute> PluginRegistry::FindInstance(const std::string& instanceId) const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto instanceIterator = m_instances.find(instanceId);
    if (instanceIterator == m_instances.end() || instanceIterator->second.leaseExpiresAt <= m_options.clockNow()) {
        return std::nullopt;
    }
    return instanceIterator->second;
}

std::optional<PluginRoute> PluginRegistry::SelectByRouteKey(const std::string& routeKey)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto routeIterator = m_routeInstances.find(routeKey);
    if (routeIterator == m_routeInstances.end()) {
        return std::nullopt;
    }

    const auto now = m_options.clockNow();
    std::vector<std::string> candidates;
    for (const auto& instanceId : routeIterator->second) {
        const auto instanceIterator = m_instances.find(instanceId);
        if (instanceIterator != m_instances.end() && instanceIterator->second.leaseExpiresAt > now) {
            candidates.push_back(instanceId);
        }
    }
    if (candidates.empty()) {
        return std::nullopt;
    }

    std::size_t& cursor = m_routeRoundRobinCursor[routeKey];
    const std::string& selectedInstanceId = candidates[cursor % candidates.size()];
    ++cursor;
    return m_instances.at(selectedInstanceId);
}

std::optional<int> PluginRegistry::FindPort(const std::string& routeKey) const
{
    const auto route = FindRoute(routeKey);
    return route.has_value() ? std::optional<int>(route->port) : std::nullopt;
}

std::optional<std::string> PluginRegistry::FindRouteKeyByFunction(const std::string& function) const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto functionIterator = m_funcToRoute.find(function);
    if (functionIterator == m_funcToRoute.end() ||
        !HasLiveRouteNoLock(functionIterator->second, m_options.clockNow())) {
        return std::nullopt;
    }
    return functionIterator->second;
}

std::optional<std::string> PluginRegistry::ResolveModelRouteKey(std::int64_t pluginId) const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto modelIterator = m_pluginIdToRoute.find(pluginId);
    if (modelIterator == m_pluginIdToRoute.end() || !HasLiveRouteNoLock(modelIterator->second, m_options.clockNow())) {
        return std::nullopt;
    }
    return modelIterator->second;
}

std::vector<PluginRoute> PluginRegistry::ListAll() const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto now = m_options.clockNow();
    std::vector<PluginRoute> result;
    result.reserve(m_instances.size());
    for (const auto& instanceEntry : m_instances) {
        if (instanceEntry.second.leaseExpiresAt > now) {
            result.push_back(instanceEntry.second);
        }
    }
    return result;
}

size_t PluginRegistry::Count() const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto now = m_options.clockNow();
    return static_cast<std::size_t>(std::count_if(m_instances.begin(), m_instances.end(), [&now](const auto& entry) {
        return entry.second.leaseExpiresAt > now;
    }));
}

void PluginRegistry::Clear()
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    m_instances.clear();
    m_routeInstances.clear();
    m_routeRoundRobinCursor.clear();
    m_funcToRoute.clear();
    m_pluginIdToRoute.clear();
}

std::optional<PluginRoute> PluginRegistry::RemoveIfMatches(const PluginInstanceSnapshot& instanceSnapshot)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto instanceIterator = m_instances.find(instanceSnapshot.instanceId);
    if (instanceIterator == m_instances.end() || !IsSameSnapshot(instanceIterator->second, instanceSnapshot)) {
        return std::nullopt;
    }
    PluginRoute removedRoute = instanceIterator->second;
    RemoveRouteIndex(instanceIterator->second);
    m_instances.erase(instanceIterator);
    RebuildCompatibilityIndexes(m_options.clockNow());
    return removedRoute;
}

void PluginRegistry::AddRouteIndex(const PluginRoute& route)
{
    m_routeInstances[route.routeKey].push_back(route.instanceId);
}

void PluginRegistry::RemoveRouteIndex(const PluginRoute& route)
{
    auto routeIterator = m_routeInstances.find(route.routeKey);
    if (routeIterator != m_routeInstances.end()) {
        EraseInstanceId(&routeIterator->second, route.instanceId);
        if (routeIterator->second.empty()) {
            m_routeInstances.erase(routeIterator);
            m_routeRoundRobinCursor.erase(route.routeKey);
        }
    }
}

void PluginRegistry::RebuildCompatibilityIndexes(std::chrono::steady_clock::time_point now)
{
    m_funcToRoute.clear();
    m_pluginIdToRoute.clear();
    for (const auto& instanceEntry : m_instances) {
        const PluginRoute& route = instanceEntry.second;
        if (route.leaseExpiresAt <= now) {
            continue;
        }
        if (route.pluginId >= 0) {
            m_pluginIdToRoute.emplace(route.pluginId, route.routeKey);
        }
        for (const auto& function : route.functions) {
            m_funcToRoute.emplace(function, route.routeKey);
        }
    }
}

bool PluginRegistry::HasLiveRouteNoLock(const std::string& routeKey, std::chrono::steady_clock::time_point now) const
{
    const auto routeIterator = m_routeInstances.find(routeKey);
    if (routeIterator == m_routeInstances.end()) {
        return false;
    }
    return std::any_of(routeIterator->second.begin(), routeIterator->second.end(), [&](const std::string& instanceId) {
        const auto instanceIterator = m_instances.find(instanceId);
        return instanceIterator != m_instances.end() && instanceIterator->second.leaseExpiresAt > now;
    });
}

bool PluginRegistry::HasStableDescriptorConflict(const PluginRegistrationClaim& claim) const
{
    const auto routeIterator = m_routeInstances.find(claim.routeKey);
    if (routeIterator == m_routeInstances.end()) {
        return false;
    }
    for (const auto& instanceId : routeIterator->second) {
        const auto instanceIterator = m_instances.find(instanceId);
        if (instanceIterator == m_instances.end() || instanceIterator->second.leaseExpiresAt <= m_options.clockNow()) {
            continue;
        }
        const PluginRoute& route = instanceIterator->second;
        return route.pluginVersion != claim.pluginVersion || route.pluginType != claim.pluginType ||
               route.metadataDigest != claim.metadataDigest || route.modelInfo != claim.modelInfo ||
               route.pluginId != claim.pluginId || route.functions != claim.functions;
    }
    return false;
}

bool PluginRegistry::IsSameClaim(const PluginRoute& route, const PluginRegistrationClaim& claim)
{
    return route.routeKey == claim.routeKey && route.instanceId == claim.instanceId &&
           route.advertisedEndpoint == claim.advertisedEndpoint && route.pluginVersion == claim.pluginVersion &&
           route.pluginType == claim.pluginType && route.metadataDigest == claim.metadataDigest &&
           route.modelInfo == claim.modelInfo && route.protocolVersion == claim.protocolVersion &&
           route.port == claim.port && route.pluginId == claim.pluginId && route.functions == claim.functions;
}

bool PluginRegistry::IsSameSnapshot(const PluginRoute& route, const PluginInstanceSnapshot& instanceSnapshot)
{
    return route.routeKey == instanceSnapshot.routeKey && route.instanceId == instanceSnapshot.instanceId &&
           route.advertisedEndpoint == instanceSnapshot.advertisedEndpoint &&
           route.leaseExpiresAt == instanceSnapshot.leaseExpiresAt;
}

}  // namespace dcp
