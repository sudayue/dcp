/**
 * @file WorkerDirectory.cpp
 * @brief Master 侧 Worker route_key 快照目录实现（核心）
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

WorkerRegisterResult WorkerDirectory::RegisterWorker(const std::string& endpoint, const std::string& workerInstanceId)
{
    if (endpoint.empty() || workerInstanceId.empty()) {
        return {};
    }

    std::lock_guard<bthread::Mutex> lock(m_mutex);
    auto workerIterator = m_workers.find(endpoint);
    if (workerIterator != m_workers.end() && workerIterator->second.instanceId == workerInstanceId) {
        return {true, std::nullopt};
    }

    std::optional<WorkerSession> replacedSession;
    if (workerIterator != m_workers.end()) {
        replacedSession = WorkerSession{endpoint, workerIterator->second.instanceId};
        RemoveWorkerRoutes(endpoint, workerIterator->second);
    }

    WorkerState state;
    state.instanceId = workerInstanceId;
    state.updatedAt = std::chrono::steady_clock::now();
    m_workers[endpoint] = std::move(state);
    return {true, replacedSession};
}

bool WorkerDirectory::UnregisterWorker(const std::string& endpoint, const std::string& workerInstanceId)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    auto workerIterator = m_workers.find(endpoint);
    if (workerIterator == m_workers.end() || workerInstanceId.empty() ||
        workerIterator->second.instanceId != workerInstanceId) {
        return false;
    }
    RemoveWorkerRoutes(endpoint, workerIterator->second);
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
        !std::all_of(snapshot.plugins.begin(), snapshot.plugins.end(), &WorkerDirectory::IsValidPlugin)) {
        return {SnapshotApplyStatus::kInvalid, "快照包含无效插件描述"};
    }

    std::lock_guard<bthread::Mutex> lock(m_mutex);
    auto workerIterator = m_workers.find(snapshot.endpoint);
    if (workerIterator != m_workers.end() && workerIterator->second.instanceId != snapshot.workerInstanceId) {
        return {SnapshotApplyStatus::kInvalid, "Worker 实例未注册或已被替换"};
    }
    if (HasModelConflict(snapshot)) {
        return {SnapshotApplyStatus::kConflict, "Model ID 映射冲突"};
    }

    if (workerIterator == m_workers.end()) {
        WorkerState newState;
        newState.instanceId = snapshot.workerInstanceId;
        newState.updatedAt = std::chrono::steady_clock::now();
        workerIterator = m_workers.emplace(snapshot.endpoint, std::move(newState)).first;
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

    RemoveWorkerRoutes(snapshot.endpoint, state);
    state.revision = snapshot.revision;
    state.supportedRouteKeys = snapshot.supportedRouteKeys;
    state.activeTasks = snapshot.activeTasks;
    state.maxTasks = snapshot.maxTasks;
    state.plugins = snapshot.plugins;
    state.updatedAt = std::chrono::steady_clock::now();
    state.hasSnapshot = true;
    AddWorkerRoutes(snapshot.endpoint, state);
    return {SnapshotApplyStatus::kApplied, "快照已应用"};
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
    const auto routeEndpoints = m_workerEndpointsByRoute.find(routeKey);
    if (routeEndpoints == m_workerEndpointsByRoute.end() || routeEndpoints->second.empty()) {
        return {WorkerRouteSelectionStatus::kNotFound, std::nullopt};
    }

    std::vector<std::string> candidates;
    bool routeExists = false;
    for (const auto& endpoint : routeEndpoints->second) {
        const auto workerEntry = m_workers.find(endpoint);
        if (workerEntry == m_workers.end() || !IsFresh(workerEntry->second, now)) {
            continue;
        }
        const WorkerState& state = workerEntry->second;
        routeExists = true;
        if (state.activeTasks >= state.maxTasks || excludedEndpoints.count(endpoint) != 0) {
            continue;
        }
        candidates.push_back(endpoint);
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
    std::size_t& cursor = m_roundRobinCursorByRoute[routeKey];
    const std::string& endpoint = candidates[cursor % equalLoadCount];
    ++cursor;
    const WorkerState& state = m_workers.at(endpoint);
    return {WorkerRouteSelectionStatus::kReady, WorkerDispatchTarget{endpoint, state.instanceId}};
}

bool WorkerDirectory::IsWorkerAvailable(const std::string& endpoint, const std::string& workerInstanceId) const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto worker = m_workers.find(endpoint);
    return worker != m_workers.end() && worker->second.instanceId == workerInstanceId &&
           IsFresh(worker->second, std::chrono::steady_clock::now());
}

std::size_t WorkerDirectory::WorkerCount() const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_workers.size();
}

std::uint64_t WorkerDirectory::GetAcceptedSnapshotRevision(const std::string& endpoint) const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto worker = m_workers.find(endpoint);
    return worker == m_workers.end() || !worker->second.hasSnapshot ? 0 : worker->second.revision;
}

bool WorkerDirectory::IsFresh(const WorkerState& state, std::chrono::steady_clock::time_point now) const
{
    if (!state.hasSnapshot) {
        return false;
    }
    if (m_snapshotTtl <= std::chrono::milliseconds::zero()) {
        return false;
    }
    constexpr auto kMaxComparableSnapshotTtl =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::duration::max());
    if (m_snapshotTtl > kMaxComparableSnapshotTtl) {
        return true;
    }
    return now - state.updatedAt <= std::chrono::duration_cast<std::chrono::steady_clock::duration>(m_snapshotTtl);
}

bool WorkerDirectory::SnapshotsEqual(const WorkerState& state, const WorkerPluginSnapshot& snapshot)
{
    return state.supportedRouteKeys == snapshot.supportedRouteKeys && state.activeTasks == snapshot.activeTasks &&
           state.maxTasks == snapshot.maxTasks && state.plugins.size() == snapshot.plugins.size() &&
           std::equal(state.plugins.begin(), state.plugins.end(), snapshot.plugins.begin(),
                      [](const dcp::v1::PluginDescriptor& left, const dcp::v1::PluginDescriptor& right) {
                          return left.SerializeAsString() == right.SerializeAsString();
                      });
}

std::vector<ModelDescriptor> WorkerDirectory::ListModels() const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto now = std::chrono::steady_clock::now();
    std::unordered_map<int, ModelDescriptor> modelsById;
    for (const auto& workerEntry : m_workers) {
        const WorkerState& state = workerEntry.second;
        if (!IsFresh(state, now)) {
            continue;
        }
        for (const auto& plugin : state.plugins) {
            if (plugin.plugin_type() != kModelPluginType) {
                continue;
            }
            modelsById.emplace(plugin.catalog_id(),
                               ModelDescriptor{plugin.catalog_id(), plugin.route_key(), plugin.model_info()});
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
        const WorkerState& state = workerEntry.second;
        if (!IsFresh(state, now)) {
            continue;
        }
        std::unordered_set<std::string> workerAlgorithms;
        for (const auto& plugin : state.plugins) {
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

bool WorkerDirectory::IsValidPlugin(const dcp::v1::PluginDescriptor& plugin)
{
    if (plugin.route_key().empty()) {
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

bool WorkerDirectory::HasModelConflict(const WorkerPluginSnapshot& snapshot) const
{
    // 调用方已持有 m_mutex，直接内联新鲜度判断避免重复加锁
    const auto now = std::chrono::steady_clock::now();
    std::unordered_map<int, std::string> modelOwners;
    for (const auto& workerEntry : m_workers) {
        if (workerEntry.first == snapshot.endpoint) {
            continue;
        }
        const WorkerState& state = workerEntry.second;
        if (!IsFresh(state, now)) {
            continue;
        }
        for (const auto& plugin : state.plugins) {
            if (plugin.plugin_type() == kModelPluginType) {
                modelOwners.emplace(plugin.catalog_id(), plugin.route_key());
            }
        }
    }
    for (const auto& plugin : snapshot.plugins) {
        if (plugin.plugin_type() != kModelPluginType) {
            continue;
        }
        auto [ownerIterator, inserted] = modelOwners.emplace(plugin.catalog_id(), plugin.route_key());
        if (!inserted && ownerIterator->second != plugin.route_key()) {
            return true;
        }
    }
    return false;
}

void WorkerDirectory::AddWorkerRoutes(const std::string& endpoint, const WorkerState& state)
{
    for (const auto& routeKey : state.supportedRouteKeys) {
        m_workerEndpointsByRoute[routeKey].insert(endpoint);
    }
}

void WorkerDirectory::RemoveWorkerRoutes(const std::string& endpoint, const WorkerState& state)
{
    for (const auto& routeKey : state.supportedRouteKeys) {
        auto routeEndpoints = m_workerEndpointsByRoute.find(routeKey);
        if (routeEndpoints == m_workerEndpointsByRoute.end()) {
            continue;
        }
        routeEndpoints->second.erase(endpoint);
        if (routeEndpoints->second.empty()) {
            m_workerEndpointsByRoute.erase(routeEndpoints);
            m_roundRobinCursorByRoute.erase(routeKey);
        }
    }
}

}  // namespace dcp
