/*
DCP 分布式计算平台
基于 brpc 和 protobuf 构建

本程序为自由软件，遵循 GPL-3.0 许可证
*/

/**
 * @file PluginRegistry.cpp
 * @brief Worker 侧插件实例路由表实现
 */

#include "PluginRegistry.h"

#include <utility>

#include "Log/Log.h"
#include "Uuid/Uuid.h"

namespace dcp {

namespace {

bool IsSameClaim(const PluginRoute& route, const PluginRegistrationClaim& claim)
{
    return route.pluginId == claim.pluginId && route.instanceId == claim.instanceId &&
           route.advertisedEndpoint == claim.advertisedEndpoint && route.pluginVersion == claim.pluginVersion &&
           route.pluginType == claim.pluginType && route.metadataDigest == claim.metadataDigest &&
           route.modelInfo == claim.modelInfo && route.port == claim.port && route.catalogId == claim.catalogId &&
           route.functions == claim.functions && route.legacy == claim.legacy;
}

bool IsSameIdentity(const PluginRoute& route, const PluginRouteIdentity& identity)
{
    return route.pluginId == identity.pluginId && route.instanceId == identity.instanceId &&
           route.advertisedEndpoint == identity.advertisedEndpoint && route.generation == identity.generation &&
           route.leaseToken == identity.leaseToken;
}

}  // namespace

PluginRouteIdentity PluginRoute::Identity() const
{
    return {pluginId, instanceId, advertisedEndpoint, generation, leaseToken};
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

    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto now = std::chrono::steady_clock::now();

    if (claim.catalogId >= 0) {
        auto catalogIterator = m_idToPlugin.find(claim.catalogId);
        if (catalogIterator != m_idToPlugin.end() && catalogIterator->second != claim.pluginId) {
            return {PluginRegistrationStatus::kConflict, {}, "catalog id 已被其他插件占用"};
        }
    }

    auto existingIterator = m_routes.find(claim.pluginId);
    if (existingIterator != m_routes.end() && claim.legacy && !existingIterator->second.legacy) {
        return {PluginRegistrationStatus::kConflict, existingIterator->second, "旧版注册不能覆盖新版插件实例"};
    }
    if (existingIterator != m_routes.end() && IsSameClaim(existingIterator->second, claim)) {
        if (existingIterator->second.leaseExpiresAt <= now) {
            RemoveIndexes(existingIterator->second);
        } else {
            existingIterator->second.leaseExpiresAt = now + claim.leaseTtl;
            return {PluginRegistrationStatus::kIdempotent, existingIterator->second, "幂等重复注册"};
        }
    }

    if (existingIterator != m_routes.end() && existingIterator->second.leaseExpiresAt > now) {
        RemoveIndexes(existingIterator->second);
    }

    PluginRoute route;
    route.pluginId = claim.pluginId;
    route.instanceId = claim.instanceId;
    route.advertisedEndpoint = claim.advertisedEndpoint;
    route.pluginVersion = claim.pluginVersion;
    route.pluginType = claim.pluginType;
    route.metadataDigest = claim.metadataDigest;
    route.modelInfo = claim.modelInfo;
    route.generation = m_nextGeneration++;
    route.leaseToken = GenerateUuidV4();
    route.port = claim.port;
    route.catalogId = claim.catalogId;
    route.functions = claim.functions;
    route.legacy = claim.legacy;
    route.leaseExpiresAt = now + claim.leaseTtl;

    m_routes[claim.pluginId] = route;
    AddIndexes(route);

    INFOLOG("插件实例已注册: plugin_id=%s instance_id=%s endpoint=%s generation=%llu", route.pluginId.c_str(),
            route.instanceId.c_str(), route.advertisedEndpoint.c_str(),
            static_cast<unsigned long long>(route.generation));
    return {PluginRegistrationStatus::kRegistered, std::move(route), "注册成功"};
}

bool PluginRegistry::Register(const std::string& pluginId, int port, int catalogId,
                              const std::vector<std::string>& functions)
{
    PluginRegistrationClaim claim;
    claim.pluginId = pluginId;
    claim.instanceId = "legacy:" + pluginId + ":" + std::to_string(port);
    claim.advertisedEndpoint = "127.0.0.1:" + std::to_string(port);
    claim.port = port;
    claim.catalogId = catalogId;
    claim.functions = functions;
    claim.legacy = true;
    return Register(claim).IsSuccess();
}

bool PluginRegistry::Unregister(const PluginRouteIdentity& identity)
{
    return RemoveIfMatches(identity);
}

bool PluginRegistry::CompareAndEvict(const PluginRouteIdentity& identity)
{
    return RemoveIfMatches(identity);
}

bool PluginRegistry::Renew(const PluginRouteIdentity& identity, std::chrono::milliseconds leaseTtl)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    auto routeIterator = m_routes.find(identity.pluginId);
    const auto now = std::chrono::steady_clock::now();
    if (routeIterator == m_routes.end() || routeIterator->second.leaseExpiresAt <= now ||
        !IsSameIdentity(routeIterator->second, identity)) {
        return false;
    }
    routeIterator->second.leaseExpiresAt = now + leaseTtl;
    return true;
}

std::vector<PluginRoute> PluginRegistry::TakeExpiredRoutes()
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto now = std::chrono::steady_clock::now();
    std::vector<PluginRoute> expiredRoutes;
    for (auto routeIterator = m_routes.begin(); routeIterator != m_routes.end();) {
        if (routeIterator->second.leaseExpiresAt > now) {
            ++routeIterator;
            continue;
        }
        expiredRoutes.push_back(routeIterator->second);
        RemoveIndexes(routeIterator->second);
        routeIterator = m_routes.erase(routeIterator);
    }
    return expiredRoutes;
}

bool PluginRegistry::UnregisterLegacy(const std::string& pluginId)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    auto routeIterator = m_routes.find(pluginId);
    if (routeIterator == m_routes.end() || !routeIterator->second.legacy) {
        return false;
    }
    RemoveIndexes(routeIterator->second);
    m_routes.erase(routeIterator);
    return true;
}

std::optional<PluginRoute> PluginRegistry::FindRoute(const std::string& pluginId) const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    auto routeIterator = m_routes.find(pluginId);
    if (routeIterator == m_routes.end()) {
        return std::nullopt;
    }
    return routeIterator->second;
}

std::optional<int> PluginRegistry::FindPort(const std::string& pluginId) const
{
    auto route = FindRoute(pluginId);
    if (!route.has_value()) {
        return std::nullopt;
    }
    return route->port;
}

std::optional<std::string> PluginRegistry::FindPluginByFunction(const std::string& function) const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    auto functionIterator = m_funcToPlugin.find(function);
    if (functionIterator == m_funcToPlugin.end()) {
        return std::nullopt;
    }
    return functionIterator->second;
}

std::optional<std::string> PluginRegistry::FindPluginById(int id) const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    auto idIterator = m_idToPlugin.find(id);
    if (idIterator == m_idToPlugin.end()) {
        return std::nullopt;
    }
    return idIterator->second;
}

std::vector<PluginRoute> PluginRegistry::ListAll() const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    std::vector<PluginRoute> result;
    result.reserve(m_routes.size());
    for (const auto& routeEntry : m_routes) {
        result.push_back(routeEntry.second);
    }
    return result;
}

size_t PluginRegistry::Count() const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_routes.size();
}

void PluginRegistry::Clear()
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    m_routes.clear();
    m_funcToPlugin.clear();
    m_idToPlugin.clear();
}

bool PluginRegistry::RemoveIfMatches(const PluginRouteIdentity& identity)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    auto routeIterator = m_routes.find(identity.pluginId);
    if (routeIterator == m_routes.end() || !IsSameIdentity(routeIterator->second, identity)) {
        return false;
    }
    RemoveIndexes(routeIterator->second);
    m_routes.erase(routeIterator);
    return true;
}

void PluginRegistry::RemoveIndexes(const PluginRoute& route)
{
    for (const auto& function : route.functions) {
        auto functionIterator = m_funcToPlugin.find(function);
        if (functionIterator != m_funcToPlugin.end() && functionIterator->second == route.pluginId) {
            m_funcToPlugin.erase(functionIterator);
        }
    }
    if (route.catalogId >= 0) {
        auto idIterator = m_idToPlugin.find(route.catalogId);
        if (idIterator != m_idToPlugin.end() && idIterator->second == route.pluginId) {
            m_idToPlugin.erase(idIterator);
        }
    }
}

void PluginRegistry::AddIndexes(const PluginRoute& route)
{
    if (route.catalogId >= 0) {
        m_idToPlugin[route.catalogId] = route.pluginId;
    }
    for (const auto& function : route.functions) {
        auto functionIterator = m_funcToPlugin.find(function);
        if (functionIterator != m_funcToPlugin.end() && functionIterator->second != route.pluginId) {
            WARNLOG("算法索引被重新映射: function=%s old_plugin=%s new_plugin=%s", function.c_str(),
                    functionIterator->second.c_str(), route.pluginId.c_str());
        }
        m_funcToPlugin[function] = route.pluginId;
    }
}

}  // namespace dcp
