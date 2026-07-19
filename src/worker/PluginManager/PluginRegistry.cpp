/**
 * @file PluginRegistry.cpp
 * @brief Worker 侧多实例插件路由表实现
 */

#include "PluginRegistry.h"

#include <algorithm>
#include <utility>

#include <nlohmann/json.hpp>

#include "Log/Log.h"
#include "PluginManager/PluginKind.h"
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
        if (normalizedClaim->modelId != -1 || !normalizedClaim->modelInfo.empty() ||
            !normalizedClaim->functions.empty()) {
            return "缺少兼容元数据类型";
        }
        return std::nullopt;
    }

    const std::optional<PluginKind> pluginKind = ParsePluginKind(normalizedClaim->pluginType);
    if (!pluginKind.has_value()) {
        return "插件类型无效";
    }
    if (*pluginKind == PluginKind::kHost) {
        if (normalizedClaim->modelId != -1 || !normalizedClaim->modelInfo.empty()) {
            return "Host 插件不能声明 Model ID 或模型描述";
        }
        return std::nullopt;
    }

    if (normalizedClaim->modelId < 0 || normalizedClaim->modelInfo.empty()) {
        return "模型插件缺少 Model ID 或模型描述";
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

PluginRouteIdentity PluginRoute::Identity() const
{
    return {pluginId, instanceId, advertisedEndpoint, leaseExpiresAt};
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
    if (claim.pluginId.empty() || claim.instanceId.empty() || claim.advertisedEndpoint.empty() || claim.port <= 0 ||
        claim.port > 65535) {
        return {PluginRegistrationStatus::kInvalid, {}, "插件注册声明不完整"};
    }

    PluginRegistrationClaim normalizedClaim;
    const std::optional<std::string> validationError = ValidateAndNormalizeClaim(claim, &normalizedClaim);
    if (validationError.has_value()) {
        return {PluginRegistrationStatus::kInvalid, {}, *validationError};
    }

    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto now = std::chrono::steady_clock::now();
    auto existingIterator = m_instances.find(normalizedClaim.instanceId);
    if (existingIterator != m_instances.end() && existingIterator->second.leaseExpiresAt <= now) {
        RemoveRouteIndex(existingIterator->second);
        m_instances.erase(existingIterator);
        RebuildCompatibilityIndexes();
        existingIterator = m_instances.end();
    }
    if (existingIterator != m_instances.end()) {
        if (!IsSameClaim(existingIterator->second, normalizedClaim)) {
            return {PluginRegistrationStatus::kConflict, existingIterator->second,
                    "instance_id 已被不同 Plugin 身份使用"};
        }
        existingIterator->second.leaseExpiresAt = now + normalizedClaim.leaseTtl;
        existingIterator->second.consecutiveHealthFailures = 0;
        return {PluginRegistrationStatus::kIdempotent, existingIterator->second, "幂等重复注册"};
    }

    if (HasStableDescriptorConflict(normalizedClaim)) {
        return {PluginRegistrationStatus::kConflict, {}, "同一 plugin_id 的实例描述不一致"};
    }
    if (normalizedClaim.modelId >= 0) {
        const auto modelIterator = m_modelIdToPlugin.find(normalizedClaim.modelId);
        if (modelIterator != m_modelIdToPlugin.end() && modelIterator->second != normalizedClaim.pluginId) {
            return {PluginRegistrationStatus::kConflict, {}, "Model ID 已被其他插件占用"};
        }
    }

    PluginRoute route;
    route.routeKey = normalizedClaim.routeKey;
    route.pluginId = normalizedClaim.pluginId;
    route.instanceId = normalizedClaim.instanceId;
    route.advertisedEndpoint = normalizedClaim.advertisedEndpoint;
    route.pluginVersion = normalizedClaim.pluginVersion;
    route.pluginType = normalizedClaim.pluginType;
    route.metadataDigest = normalizedClaim.metadataDigest;
    route.modelInfo = normalizedClaim.modelInfo;
    route.protocolVersion = normalizedClaim.protocolVersion;
    route.port = normalizedClaim.port;
    route.modelId = normalizedClaim.modelId;
    route.functions = normalizedClaim.functions;
    route.leaseExpiresAt = now + normalizedClaim.leaseTtl;

    m_instances.emplace(route.instanceId, route);
    AddRouteIndex(route);
    RebuildCompatibilityIndexes();
    INFOLOG("Plugin 实例已注册: route_key=%s plugin_id=%s instance_id=%s endpoint=%s", route.routeKey.c_str(),
            route.pluginId.c_str(), route.instanceId.c_str(), route.advertisedEndpoint.c_str());
    return {PluginRegistrationStatus::kRegistered, std::move(route), "注册成功"};
}

bool PluginRegistry::Unregister(const std::string& pluginId, const std::string& instanceId)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto instanceIterator = m_instances.find(instanceId);
    if (instanceIterator == m_instances.end() || instanceIterator->second.pluginId != pluginId) {
        return false;
    }
    RemoveRouteIndex(instanceIterator->second);
    m_instances.erase(instanceIterator);
    RebuildCompatibilityIndexes();
    return true;
}

bool PluginRegistry::CompareAndEvict(const PluginRouteIdentity& identity)
{
    PluginRoute removedRoute;
    return RemoveIfMatches(identity, &removedRoute);
}

bool PluginRegistry::Renew(const std::string& pluginId, const std::string& instanceId,
                           std::chrono::milliseconds leaseTtl)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto instanceIterator = m_instances.find(instanceId);
    const auto now = std::chrono::steady_clock::now();
    if (instanceIterator == m_instances.end() || instanceIterator->second.pluginId != pluginId ||
        instanceIterator->second.leaseExpiresAt <= now) {
        return false;
    }
    instanceIterator->second.leaseExpiresAt = now + leaseTtl;
    return true;
}

std::optional<PluginRoute> PluginRegistry::RecordHealthFailure(const PluginRouteIdentity& identity,
                                                               std::uint32_t threshold)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto instanceIterator = m_instances.find(identity.instanceId);
    if (instanceIterator == m_instances.end() || !IsSameIdentity(instanceIterator->second, identity)) {
        return std::nullopt;
    }
    ++instanceIterator->second.consecutiveHealthFailures;
    if (instanceIterator->second.consecutiveHealthFailures < std::max<std::uint32_t>(1, threshold)) {
        return std::nullopt;
    }

    PluginRoute removedRoute = instanceIterator->second;
    RemoveRouteIndex(removedRoute);
    m_instances.erase(instanceIterator);
    RebuildCompatibilityIndexes();
    return removedRoute;
}

bool PluginRegistry::RecordHealthSuccess(const PluginRouteIdentity& identity)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto instanceIterator = m_instances.find(identity.instanceId);
    if (instanceIterator == m_instances.end() || !IsSameIdentity(instanceIterator->second, identity)) {
        return false;
    }
    instanceIterator->second.consecutiveHealthFailures = 0;
    return true;
}

std::vector<PluginRoute> PluginRegistry::TakeExpiredRoutes()
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto now = std::chrono::steady_clock::now();
    std::vector<PluginRoute> expiredRoutes;
    for (auto instanceIterator = m_instances.begin(); instanceIterator != m_instances.end();) {
        if (instanceIterator->second.leaseExpiresAt > now) {
            ++instanceIterator;
            continue;
        }
        expiredRoutes.push_back(instanceIterator->second);
        RemoveRouteIndex(instanceIterator->second);
        instanceIterator = m_instances.erase(instanceIterator);
    }
    if (!expiredRoutes.empty()) {
        RebuildCompatibilityIndexes();
    }
    return expiredRoutes;
}

std::optional<PluginRoute> PluginRegistry::FindRoute(const std::string& pluginId) const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto pluginIterator = m_pluginInstances.find(pluginId);
    if (pluginIterator == m_pluginInstances.end()) {
        return std::nullopt;
    }
    const auto now = std::chrono::steady_clock::now();
    for (const auto& instanceId : pluginIterator->second) {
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
    if (instanceIterator == m_instances.end() ||
        instanceIterator->second.leaseExpiresAt <= std::chrono::steady_clock::now()) {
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

    const auto now = std::chrono::steady_clock::now();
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

std::optional<int> PluginRegistry::FindPort(const std::string& pluginId) const
{
    const auto route = FindRoute(pluginId);
    return route.has_value() ? std::optional<int>(route->port) : std::nullopt;
}

std::optional<std::string> PluginRegistry::FindPluginByFunction(const std::string& function) const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto functionIterator = m_funcToPlugin.find(function);
    return functionIterator == m_funcToPlugin.end() ? std::nullopt
                                                    : std::optional<std::string>(functionIterator->second);
}

std::optional<std::string> PluginRegistry::ResolveModelPluginId(int modelId) const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto modelIterator = m_modelIdToPlugin.find(modelId);
    return modelIterator == m_modelIdToPlugin.end() ? std::nullopt : std::optional<std::string>(modelIterator->second);
}

std::vector<PluginRoute> PluginRegistry::ListAll() const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto now = std::chrono::steady_clock::now();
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
    return m_instances.size();
}

void PluginRegistry::Clear()
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    m_instances.clear();
    m_routeInstances.clear();
    m_pluginInstances.clear();
    m_routeRoundRobinCursor.clear();
    m_funcToPlugin.clear();
    m_modelIdToPlugin.clear();
}

bool PluginRegistry::RemoveIfMatches(const PluginRouteIdentity& identity, PluginRoute* removedRoute)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto instanceIterator = m_instances.find(identity.instanceId);
    if (instanceIterator == m_instances.end() || !IsSameIdentity(instanceIterator->second, identity)) {
        return false;
    }
    *removedRoute = instanceIterator->second;
    RemoveRouteIndex(instanceIterator->second);
    m_instances.erase(instanceIterator);
    RebuildCompatibilityIndexes();
    return true;
}

void PluginRegistry::AddRouteIndex(const PluginRoute& route)
{
    m_routeInstances[route.routeKey].push_back(route.instanceId);
    m_pluginInstances[route.pluginId].push_back(route.instanceId);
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
    auto pluginIterator = m_pluginInstances.find(route.pluginId);
    if (pluginIterator != m_pluginInstances.end()) {
        EraseInstanceId(&pluginIterator->second, route.instanceId);
        if (pluginIterator->second.empty()) {
            m_pluginInstances.erase(pluginIterator);
        }
    }
}

void PluginRegistry::RebuildCompatibilityIndexes()
{
    m_funcToPlugin.clear();
    m_modelIdToPlugin.clear();
    for (const auto& instanceEntry : m_instances) {
        const PluginRoute& route = instanceEntry.second;
        if (route.modelId >= 0) {
            m_modelIdToPlugin.emplace(route.modelId, route.pluginId);
        }
        for (const auto& function : route.functions) {
            m_funcToPlugin.emplace(function, route.pluginId);
        }
    }
}

bool PluginRegistry::HasStableDescriptorConflict(const PluginRegistrationClaim& claim) const
{
    const auto pluginIterator = m_pluginInstances.find(claim.pluginId);
    if (pluginIterator == m_pluginInstances.end()) {
        return false;
    }
    for (const auto& instanceId : pluginIterator->second) {
        const auto instanceIterator = m_instances.find(instanceId);
        if (instanceIterator == m_instances.end()) {
            continue;
        }
        const PluginRoute& route = instanceIterator->second;
        return route.routeKey != claim.routeKey || route.pluginVersion != claim.pluginVersion ||
               route.pluginType != claim.pluginType || route.metadataDigest != claim.metadataDigest ||
               route.modelInfo != claim.modelInfo || route.modelId != claim.modelId ||
               route.functions != claim.functions;
    }
    return false;
}

bool PluginRegistry::IsSameClaim(const PluginRoute& route, const PluginRegistrationClaim& claim)
{
    return route.routeKey == claim.routeKey && route.pluginId == claim.pluginId &&
           route.instanceId == claim.instanceId && route.advertisedEndpoint == claim.advertisedEndpoint &&
           route.pluginVersion == claim.pluginVersion && route.pluginType == claim.pluginType &&
           route.metadataDigest == claim.metadataDigest && route.modelInfo == claim.modelInfo &&
           route.protocolVersion == claim.protocolVersion && route.port == claim.port &&
           route.modelId == claim.modelId && route.functions == claim.functions;
}

bool PluginRegistry::IsSameIdentity(const PluginRoute& route, const PluginRouteIdentity& identity)
{
    return route.pluginId == identity.pluginId && route.instanceId == identity.instanceId &&
           route.advertisedEndpoint == identity.advertisedEndpoint && route.leaseExpiresAt == identity.leaseExpiresAt;
}

}  // namespace dcp
