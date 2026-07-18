/**
 * @file WorkerDirectory.cpp
 * @brief Master 侧 Worker 插件快照目录实现
 */

#include "WorkerDirectory.h"

#include <algorithm>
#include <mutex>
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

bool SnapshotApplyResult::IsAccepted() const
{
    return status == SnapshotApplyStatus::kApplied || status == SnapshotApplyStatus::kDuplicate;
}

WorkerDirectory::WorkerDirectory(std::chrono::milliseconds snapshotTtl) : m_snapshotTtl(snapshotTtl) {}

bool WorkerDirectory::HasWorker(const std::string& endpoint) const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_workers.find(endpoint) != m_workers.end();
}

void WorkerDirectory::RegisterWorker(const std::string& endpoint, const std::string& workerInstanceId)
{
    if (endpoint.empty() || workerInstanceId.empty()) {
        return;
    }

    std::lock_guard<bthread::Mutex> lock(m_mutex);
    auto workerIterator = m_workers.find(endpoint);
    if (workerIterator != m_workers.end() && workerIterator->second.instanceId == workerInstanceId) {
        return;
    }

    WorkerState state;
    state.instanceId = workerInstanceId;
    state.updatedAt = std::chrono::steady_clock::now();
    m_workers[endpoint] = std::move(state);
}

bool WorkerDirectory::UnregisterWorker(const std::string& endpoint, const std::string& workerInstanceId)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    auto workerIterator = m_workers.find(endpoint);
    if (workerIterator == m_workers.end() ||
        (!workerInstanceId.empty() && workerIterator->second.instanceId != workerInstanceId)) {
        return false;
    }
    m_workers.erase(workerIterator);
    return true;
}

SnapshotApplyResult WorkerDirectory::ApplySnapshot(const WorkerPluginSnapshot& snapshot)
{
    if (snapshot.endpoint.empty() || snapshot.workerInstanceId.empty() || snapshot.revision == 0) {
        return {SnapshotApplyStatus::kInvalid, "快照缺少 Worker 身份或 revision"};
    }
    if (snapshot.maxTasks == 0 || snapshot.activeTasks > snapshot.maxTasks ||
        !std::all_of(snapshot.supportedRouteKeys.begin(), snapshot.supportedRouteKeys.end(), &IsValidRouteKey) ||
        !std::all_of(snapshot.legacyPluginRoutes.begin(), snapshot.legacyPluginRoutes.end(),
                     [&snapshot](const dcp::v1::LegacyPluginRoute& legacyRoute) {
                         return IsValidLegacyRoute(legacyRoute, snapshot.supportedRouteKeys);
                     }) ||
        !std::all_of(snapshot.compatibilityPlugins.begin(), snapshot.compatibilityPlugins.end(),
                     &WorkerDirectory::IsValidPlugin)) {
        return {SnapshotApplyStatus::kInvalid, "快照包含无效插件描述"};
    }

    std::lock_guard<bthread::Mutex> lock(m_mutex);
    auto workerIterator = m_workers.find(snapshot.endpoint);
    if (workerIterator == m_workers.end() || workerIterator->second.instanceId != snapshot.workerInstanceId) {
        return {SnapshotApplyStatus::kInvalid, "Worker 实例未注册或已被替换"};
    }

    WorkerState& state = workerIterator->second;
    if (state.hasSnapshot && snapshot.revision < state.revision) {
        return {SnapshotApplyStatus::kStale, "忽略旧 revision 快照"};
    }
    if (state.hasSnapshot && snapshot.revision == state.revision) {
        if (SnapshotsEqual(state, snapshot)) {
            state.updatedAt = std::chrono::steady_clock::now();
            return {SnapshotApplyStatus::kDuplicate, "重复快照"};
        }
        return {SnapshotApplyStatus::kConflict, "相同 revision 的快照内容不一致"};
    }
    if (HasModelConflict(snapshot)) {
        return {SnapshotApplyStatus::kConflict, "Model ID 映射冲突"};
    }

    state.revision = snapshot.revision;
    state.supportedRouteKeys = snapshot.supportedRouteKeys;
    state.activeTasks = snapshot.activeTasks;
    state.maxTasks = snapshot.maxTasks;
    state.legacyPluginRoutes = snapshot.legacyPluginRoutes;
    state.compatibilityPlugins = snapshot.compatibilityPlugins;
    state.updatedAt = std::chrono::steady_clock::now();
    state.hasSnapshot = true;
    return {SnapshotApplyStatus::kApplied, "快照已应用"};
}

std::optional<WorkerDispatchTarget> WorkerDirectory::Select(const std::string& pluginId,
                                                            const std::unordered_set<std::string>& excludedEndpoints)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto now = std::chrono::steady_clock::now();
    std::vector<std::string> candidates;
    for (const auto& workerEntry : m_workers) {
        if (!IsFresh(workerEntry.second, now) || workerEntry.second.activeTasks >= workerEntry.second.maxTasks ||
            excludedEndpoints.count(workerEntry.first) != 0) {
            continue;
        }
        const bool hasPlugin =
            std::any_of(workerEntry.second.compatibilityPlugins.begin(), workerEntry.second.compatibilityPlugins.end(),
                        [&pluginId](const dcp::v1::PluginInfo& plugin) { return plugin.plugin_id() == pluginId; });
        if (hasPlugin) {
            candidates.push_back(workerEntry.first);
        }
    }
    if (candidates.empty()) {
        return std::nullopt;
    }

    std::sort(candidates.begin(), candidates.end());
    std::size_t& cursor = m_roundRobinCursor[pluginId];
    const std::string& endpoint = candidates[cursor % candidates.size()];
    ++cursor;
    const WorkerState& state = m_workers.at(endpoint);
    return WorkerDispatchTarget{endpoint, state.instanceId, state.revision};
}

std::optional<WorkerDispatchTarget> WorkerDirectory::SelectRoute(
    const std::string& routeKey, const std::unordered_set<std::string>& excludedEndpoints)
{
    return SelectRouteForTask(routeKey, excludedEndpoints).target;
}

WorkerRouteSelectionResult WorkerDirectory::SelectRouteForTask(const std::string& routeKey,
                                                               const std::unordered_set<std::string>& excludedEndpoints)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto now = std::chrono::steady_clock::now();
    std::vector<std::string> candidates;
    bool routeExists = false;
    for (const auto& workerEntry : m_workers) {
        const WorkerState& state = workerEntry.second;
        if (!IsFresh(state, now) || std::find(state.supportedRouteKeys.begin(), state.supportedRouteKeys.end(),
                                              routeKey) == state.supportedRouteKeys.end()) {
            continue;
        }
        routeExists = true;
        if (state.activeTasks >= state.maxTasks || excludedEndpoints.count(workerEntry.first) != 0) {
            continue;
        }
        candidates.push_back(workerEntry.first);
    }
    if (candidates.empty()) {
        return {routeExists ? WorkerRouteSelectionStatus::kUnavailable : WorkerRouteSelectionStatus::kNotFound,
                std::nullopt};
    }
    std::sort(candidates.begin(), candidates.end(), [this](const std::string& left, const std::string& right) {
        const WorkerState& leftState = m_workers.at(left);
        const WorkerState& rightState = m_workers.at(right);
        const std::uint64_t leftLoad = static_cast<std::uint64_t>(leftState.activeTasks) * rightState.maxTasks;
        const std::uint64_t rightLoad = static_cast<std::uint64_t>(rightState.activeTasks) * leftState.maxTasks;
        return leftLoad == rightLoad ? left < right : leftLoad < rightLoad;
    });
    const WorkerState& minimumLoadState = m_workers.at(candidates.front());
    std::size_t equalLoadCount = 1;
    while (equalLoadCount < candidates.size()) {
        const WorkerState& candidateState = m_workers.at(candidates[equalLoadCount]);
        const std::uint64_t candidateLoad =
            static_cast<std::uint64_t>(candidateState.activeTasks) * minimumLoadState.maxTasks;
        const std::uint64_t minimumLoad =
            static_cast<std::uint64_t>(minimumLoadState.activeTasks) * candidateState.maxTasks;
        if (candidateLoad != minimumLoad) {
            break;
        }
        ++equalLoadCount;
    }
    std::size_t& cursor = m_roundRobinCursor[routeKey];
    const std::string& endpoint = candidates[cursor % equalLoadCount];
    ++cursor;
    const WorkerState& state = m_workers.at(endpoint);
    return {WorkerRouteSelectionStatus::kReady, WorkerDispatchTarget{endpoint, state.instanceId, state.revision}};
}

LegacyRouteLookupResult WorkerDirectory::ResolveLegacyPluginRoute(const std::string& pluginId) const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto now = std::chrono::steady_clock::now();
    std::unordered_set<std::string> routeKeys;
    for (const auto& workerEntry : m_workers) {
        if (!IsFresh(workerEntry.second, now)) {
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

bool WorkerDirectory::IsWorkerAvailable(const std::string& endpoint, const std::string& workerInstanceId) const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto worker = m_workers.find(endpoint);
    return worker != m_workers.end() && worker->second.instanceId == workerInstanceId &&
           IsFresh(worker->second, std::chrono::steady_clock::now());
}

ModelLookupResult WorkerDirectory::ResolveModel(int modelId) const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto now = std::chrono::steady_clock::now();
    std::string resolvedPluginId;
    for (const auto& workerEntry : m_workers) {
        if (!IsFresh(workerEntry.second, now)) {
            continue;
        }
        for (const auto& plugin : workerEntry.second.compatibilityPlugins) {
            if (plugin.plugin_type() != kModelPluginType || plugin.catalog_id() != modelId) {
                continue;
            }
            if (resolvedPluginId.empty()) {
                resolvedPluginId = plugin.plugin_id();
            } else if (resolvedPluginId != plugin.plugin_id()) {
                return {ModelLookupStatus::kConflict, ""};
            }
        }
    }
    if (resolvedPluginId.empty()) {
        return {ModelLookupStatus::kNotFound, ""};
    }
    return {ModelLookupStatus::kResolved, resolvedPluginId};
}

std::vector<ModelDescriptor> WorkerDirectory::ListModels() const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto now = std::chrono::steady_clock::now();
    std::unordered_map<int, ModelDescriptor> modelsById;
    for (const auto& workerEntry : m_workers) {
        if (!IsFresh(workerEntry.second, now)) {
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

std::vector<AlgorithmAvailability> WorkerDirectory::ListAlgorithms() const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto now = std::chrono::steady_clock::now();
    std::unordered_map<std::string, int> workerCounts;
    for (const auto& workerEntry : m_workers) {
        if (!IsFresh(workerEntry.second, now)) {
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

std::vector<dcp::v1::PluginInfo> WorkerDirectory::ListPlugins() const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto now = std::chrono::steady_clock::now();
    std::unordered_map<std::string, dcp::v1::PluginInfo> pluginsById;
    for (const auto& workerEntry : m_workers) {
        if (!IsFresh(workerEntry.second, now)) {
            continue;
        }
        for (const auto& plugin : workerEntry.second.compatibilityPlugins) {
            pluginsById.emplace(plugin.plugin_id(), plugin);
        }
    }

    std::vector<dcp::v1::PluginInfo> result;
    result.reserve(pluginsById.size());
    for (auto& pluginEntry : pluginsById) {
        result.push_back(std::move(pluginEntry.second));
    }
    std::sort(result.begin(), result.end(), [](const dcp::v1::PluginInfo& left, const dcp::v1::PluginInfo& right) {
        return left.plugin_id() < right.plugin_id();
    });
    return result;
}

std::size_t WorkerDirectory::WorkerCount() const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_workers.size();
}

bool WorkerDirectory::IsFresh(const WorkerState& state, std::chrono::steady_clock::time_point now) const
{
    return state.hasSnapshot && now - state.updatedAt <= m_snapshotTtl;
}

bool WorkerDirectory::SnapshotsEqual(const WorkerState& state, const WorkerPluginSnapshot& snapshot)
{
    if (state.supportedRouteKeys != snapshot.supportedRouteKeys || state.activeTasks != snapshot.activeTasks ||
        state.maxTasks != snapshot.maxTasks || state.legacyPluginRoutes.size() != snapshot.legacyPluginRoutes.size() ||
        state.compatibilityPlugins.size() != snapshot.compatibilityPlugins.size()) {
        return false;
    }
    for (std::size_t index = 0; index < state.legacyPluginRoutes.size(); ++index) {
        if (state.legacyPluginRoutes[index].SerializeAsString() !=
            snapshot.legacyPluginRoutes[index].SerializeAsString()) {
            return false;
        }
    }
    for (std::size_t index = 0; index < state.compatibilityPlugins.size(); ++index) {
        if (state.compatibilityPlugins[index].SerializeAsString() !=
            snapshot.compatibilityPlugins[index].SerializeAsString()) {
            return false;
        }
    }
    return true;
}

bool WorkerDirectory::IsValidPlugin(const dcp::v1::PluginInfo& plugin)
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

bool WorkerDirectory::IsValidLegacyRoute(const dcp::v1::LegacyPluginRoute& legacyRoute,
                                         const std::vector<std::string>& supportedRouteKeys)
{
    return !legacyRoute.plugin_id().empty() && IsValidRouteKey(legacyRoute.route_key()) &&
           std::find(supportedRouteKeys.begin(), supportedRouteKeys.end(), legacyRoute.route_key()) !=
               supportedRouteKeys.end();
}

bool WorkerDirectory::HasModelConflict(const WorkerPluginSnapshot& snapshot) const
{
    std::unordered_map<int, std::string> modelOwners;
    const auto now = std::chrono::steady_clock::now();
    for (const auto& workerEntry : m_workers) {
        if (workerEntry.first == snapshot.endpoint || !IsFresh(workerEntry.second, now)) {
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
