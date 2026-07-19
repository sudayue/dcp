/**
 * @file LegacyRouteResolver.cpp
 * @brief 旧 plugin_id / model / algorithm 兼容层实现
 */

#include "LegacyRouteResolver.h"

#include <algorithm>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

#include <nlohmann/json.hpp>

#include "Protocol/ProtocolValidation.h"

namespace dcp {

namespace {
constexpr std::string_view kHostPluginType = "host";
constexpr std::string_view kModelPluginType = "model";
}  // namespace

LegacyRouteResolver::LegacyRouteResolver(WorkerDirectory* workerDirectory)
    : m_workerDirectory(workerDirectory)
{
}

SnapshotApplyResult LegacyRouteResolver::ApplySnapshotWithCompat(const WorkerPluginSnapshot& snapshot)
{
    const CompatValidationStatus compatStatus = ValidateCompat(snapshot);
    if (compatStatus == CompatValidationStatus::kInvalid) {
        return {SnapshotApplyStatus::kInvalid, "快照包含无效插件描述"};
    }
    if (compatStatus == CompatValidationStatus::kConflict) {
        return {SnapshotApplyStatus::kConflict, "Model ID 映射冲突"};
    }

    const SnapshotApplyResult result = m_workerDirectory->ApplySnapshot(snapshot);
    if (result.status == SnapshotApplyStatus::kApplied) {
        ApplyCompat(snapshot);
    }
    return result;
}

LegacyRouteLookupResult LegacyRouteResolver::ResolvePluginRoute(const std::string& pluginId) const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    std::unordered_set<std::string> routeKeys;
    for (const auto& workerEntry : m_workers) {
        if (!m_workerDirectory->IsWorkerAvailable(workerEntry.first, workerEntry.second.instanceId)) {
            continue;
        }
        for (const auto& legacyRoute : workerEntry.second.legacyPluginRoutes) {
            if (legacyRoute.plugin_id() == pluginId) {
                routeKeys.insert(legacyRoute.route_key());
            }
        }
    }
    if (routeKeys.empty()) {
        return {LegacyRouteLookupStatus::kNotFound, ""};
    }
    if (routeKeys.size() > 1) {
        return {LegacyRouteLookupStatus::kAmbiguous, ""};
    }
    return {LegacyRouteLookupStatus::kResolved, *routeKeys.begin()};
}

std::vector<ModelDescriptor> LegacyRouteResolver::ListModels() const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    std::unordered_map<int, ModelDescriptor> modelsById;
    for (const auto& workerEntry : m_workers) {
        if (!m_workerDirectory->IsWorkerAvailable(workerEntry.first, workerEntry.second.instanceId)) {
            continue;
        }
        for (const auto& plugin : workerEntry.second.compatibilityPlugins) {
            if (plugin.plugin_type() != kModelPluginType) {
                continue;
            }
            modelsById.emplace(plugin.catalog_id(),
                               ModelDescriptor{plugin.catalog_id(), plugin.plugin_id(), plugin.model_info()});
        }
    }

    std::vector<ModelDescriptor> result;
    result.reserve(modelsById.size());
    for (auto& modelEntry : modelsById) {
        result.push_back(std::move(modelEntry.second));
    }
    std::sort(result.begin(), result.end(),
              [](const ModelDescriptor& left, const ModelDescriptor& right) { return left.modelId < right.modelId; });
    return result;
}

std::vector<AlgorithmAvailability> LegacyRouteResolver::ListAlgorithms() const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    std::unordered_map<std::string, int> workerCounts;
    for (const auto& workerEntry : m_workers) {
        if (!m_workerDirectory->IsWorkerAvailable(workerEntry.first, workerEntry.second.instanceId)) {
            continue;
        }
        std::unordered_set<std::string> workerAlgorithms;
        for (const auto& plugin : workerEntry.second.compatibilityPlugins) {
            workerAlgorithms.insert(plugin.algorithms().begin(), plugin.algorithms().end());
        }
        for (const auto& algorithm : workerAlgorithms) {
            ++workerCounts[algorithm];
        }
    }

    std::vector<AlgorithmAvailability> result;
    result.reserve(workerCounts.size());
    for (const auto& workerCount : workerCounts) {
        result.push_back({workerCount.first, workerCount.second});
    }
    std::sort(result.begin(), result.end(), [](const AlgorithmAvailability& left, const AlgorithmAvailability& right) {
        return left.name < right.name;
    });
    return result;
}

void LegacyRouteResolver::OnWorkerRemoved(const std::string& endpoint, const std::string& workerInstanceId)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto iterator = m_workers.find(endpoint);
    if (iterator != m_workers.end() && (workerInstanceId.empty() || iterator->second.instanceId == workerInstanceId)) {
        m_workers.erase(iterator);
    }
}

LegacyRouteResolver::CompatValidationStatus LegacyRouteResolver::ValidateCompat(
    const WorkerPluginSnapshot& snapshot) const
{
    if (!std::all_of(snapshot.legacyPluginRoutes.begin(), snapshot.legacyPluginRoutes.end(),
                     [&snapshot](const dcp::v1::LegacyPluginRoute& legacyRoute) {
                         return IsValidLegacyRoute(legacyRoute, snapshot.supportedRouteKeys);
                     }) ||
        !std::all_of(snapshot.compatibilityPlugins.begin(), snapshot.compatibilityPlugins.end(),
                     &LegacyRouteResolver::IsValidPlugin)) {
        return CompatValidationStatus::kInvalid;
    }
    if (HasModelConflict(snapshot)) {
        return CompatValidationStatus::kConflict;
    }
    return CompatValidationStatus::kValid;
}

void LegacyRouteResolver::ApplyCompat(const WorkerPluginSnapshot& snapshot)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    LegacyWorkerState& state = m_workers[snapshot.endpoint];
    state.instanceId = snapshot.workerInstanceId;
    state.legacyPluginRoutes = snapshot.legacyPluginRoutes;
    state.compatibilityPlugins = snapshot.compatibilityPlugins;
}

bool LegacyRouteResolver::IsValidPlugin(const dcp::v1::PluginInfo& plugin)
{
    if (plugin.plugin_id().empty()) {
        return false;
    }
    if (plugin.plugin_type() != kHostPluginType && plugin.plugin_type() != kModelPluginType) {
        return false;
    }
    if (plugin.plugin_type() == kHostPluginType) {
        return plugin.catalog_id() == -1 && plugin.model_info().empty();
    }
    if (plugin.catalog_id() < 0 || plugin.model_info().empty()) {
        return false;
    }
    return !nlohmann::json::parse(plugin.model_info(), nullptr, false).is_discarded();
}

bool LegacyRouteResolver::IsValidLegacyRoute(const dcp::v1::LegacyPluginRoute& legacyRoute,
                                             const std::vector<std::string>& supportedRouteKeys)
{
    return !legacyRoute.plugin_id().empty() && IsValidRouteKey(legacyRoute.route_key()) &&
           std::find(supportedRouteKeys.begin(), supportedRouteKeys.end(), legacyRoute.route_key()) !=
               supportedRouteKeys.end();
}

bool LegacyRouteResolver::HasModelConflict(const WorkerPluginSnapshot& snapshot) const
{
    std::unordered_map<int, std::string> modelOwners;
    for (const auto& workerEntry : m_workers) {
        if (workerEntry.first == snapshot.endpoint ||
            !m_workerDirectory->IsWorkerAvailable(workerEntry.first, workerEntry.second.instanceId)) {
            continue;
        }
        for (const auto& plugin : workerEntry.second.compatibilityPlugins) {
            if (plugin.plugin_type() == kModelPluginType) {
                modelOwners.emplace(plugin.catalog_id(), plugin.plugin_id());
            }
        }
    }
    for (const auto& plugin : snapshot.compatibilityPlugins) {
        if (plugin.plugin_type() != kModelPluginType) {
            continue;
        }
        auto [ownerIterator, inserted] = modelOwners.emplace(plugin.catalog_id(), plugin.plugin_id());
        if (!inserted && ownerIterator->second != plugin.plugin_id()) {
            return true;
        }
    }
    return false;
}

}  // namespace dcp
