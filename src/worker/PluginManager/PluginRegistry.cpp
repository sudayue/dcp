/**
 * @file PluginRegistry.cpp
 * @brief Worker 侧插件实例路由表实现
 */

#include "PluginRegistry.h"

#include <utility>

#include <nlohmann/json.hpp>

#include "Plugin/PluginKind.h"
#include "Log/Log.h"
#include "Uuid/Uuid.h"

namespace dcp {

namespace {

bool IsSameClaim(const PluginRoute& route, const PluginRegistrationClaim& claim)
{
    return route.pluginId == claim.pluginId && route.instanceId == claim.instanceId &&
           route.advertisedEndpoint == claim.advertisedEndpoint && route.pluginVersion == claim.pluginVersion &&
           route.pluginType == claim.pluginType && route.metadataDigest == claim.metadataDigest &&
           route.modelInfo == claim.modelInfo && route.port == claim.port && route.modelId == claim.modelId &&
           route.functions == claim.functions && route.legacy == claim.legacy;
}

bool IsSameIdentity(const PluginRoute& route, const PluginRouteIdentity& identity)
{
    return route.pluginId == identity.pluginId && route.instanceId == identity.instanceId &&
           route.advertisedEndpoint == identity.advertisedEndpoint && route.generation == identity.generation &&
           route.leaseToken == identity.leaseToken;
}

std::optional<std::string> ValidateAndNormalizeClaim(const PluginRegistrationClaim& claim,
                                                     PluginRegistrationClaim* normalizedClaim)
{
    *normalizedClaim = claim;
    if (normalizedClaim->legacy && normalizedClaim->pluginType.empty()) {
        normalizedClaim->pluginType = normalizedClaim->modelId >= 0 || !normalizedClaim->modelInfo.empty()
                                          ? std::string(kModelPluginType)
                                          : std::string(kHostPluginType);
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
    if (modelInfo.is_discarded()) {
        return "模型描述不是合法 JSON";
    }
    return std::nullopt;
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

    PluginRegistrationClaim normalizedClaim;
    const std::optional<std::string> validationError = ValidateAndNormalizeClaim(claim, &normalizedClaim);
    if (validationError.has_value()) {
        return {PluginRegistrationStatus::kInvalid, {}, *validationError};
    }

    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto now = std::chrono::steady_clock::now();

    if (normalizedClaim.modelId >= 0) {
        auto modelIterator = m_modelIdToPlugin.find(normalizedClaim.modelId);
        if (modelIterator != m_modelIdToPlugin.end() && modelIterator->second != normalizedClaim.pluginId) {
            return {PluginRegistrationStatus::kConflict, {}, "Model ID 已被其他插件占用"};
        }
    }

    auto existingIterator = m_routes.find(normalizedClaim.pluginId);
    if (existingIterator != m_routes.end() && normalizedClaim.legacy && !existingIterator->second.legacy) {
        return {PluginRegistrationStatus::kConflict, existingIterator->second, "旧版注册不能覆盖新版插件实例"};
    }
    if (existingIterator != m_routes.end() && IsSameClaim(existingIterator->second, normalizedClaim)) {
        if (existingIterator->second.leaseExpiresAt <= now) {
            RemoveIndexes(existingIterator->second);
        } else {
            existingIterator->second.leaseExpiresAt = now + normalizedClaim.leaseTtl;
            return {PluginRegistrationStatus::kIdempotent, existingIterator->second, "幂等重复注册"};
        }
    }

    if (existingIterator != m_routes.end() && existingIterator->second.leaseExpiresAt > now) {
        RemoveIndexes(existingIterator->second);
    }

    PluginRoute route;
    route.pluginId = normalizedClaim.pluginId;
    route.instanceId = normalizedClaim.instanceId;
    route.advertisedEndpoint = normalizedClaim.advertisedEndpoint;
    route.pluginVersion = normalizedClaim.pluginVersion;
    route.pluginType = normalizedClaim.pluginType;
    route.metadataDigest = normalizedClaim.metadataDigest;
    route.modelInfo = normalizedClaim.modelInfo;
    route.generation = m_nextGeneration++;
    route.leaseToken = GenerateUuidV4();
    route.port = normalizedClaim.port;
    route.modelId = normalizedClaim.modelId;
    route.functions = normalizedClaim.functions;
    route.legacy = normalizedClaim.legacy;
    route.leaseExpiresAt = now + normalizedClaim.leaseTtl;

    m_routes[normalizedClaim.pluginId] = route;
    AddIndexes(route);

    INFOLOG("插件实例已注册: plugin_id=%s instance_id=%s endpoint=%s generation=%llu", route.pluginId.c_str(),
            route.instanceId.c_str(), route.advertisedEndpoint.c_str(),
            static_cast<unsigned long long>(route.generation));
    return {PluginRegistrationStatus::kRegistered, std::move(route), "注册成功"};
}

bool PluginRegistry::Register(const std::string& pluginId, int port, int modelId,
                              const std::vector<std::string>& functions)
{
    PluginRegistrationClaim claim;
    claim.pluginId = pluginId;
    claim.instanceId = "legacy:" + pluginId + ":" + std::to_string(port);
    claim.advertisedEndpoint = "127.0.0.1:" + std::to_string(port);
    claim.port = port;
    claim.modelId = modelId;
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

std::optional<std::string> PluginRegistry::ResolveModelPluginId(int modelId) const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    auto idIterator = m_modelIdToPlugin.find(modelId);
    if (idIterator == m_modelIdToPlugin.end()) {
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
    m_modelIdToPlugin.clear();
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
    if (route.pluginType == kModelPluginType && route.modelId >= 0) {
        auto idIterator = m_modelIdToPlugin.find(route.modelId);
        if (idIterator != m_modelIdToPlugin.end() && idIterator->second == route.pluginId) {
            m_modelIdToPlugin.erase(idIterator);
        }
    }
}

void PluginRegistry::AddIndexes(const PluginRoute& route)
{
    if (route.pluginType == kModelPluginType && route.modelId >= 0) {
        m_modelIdToPlugin[route.modelId] = route.pluginId;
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
