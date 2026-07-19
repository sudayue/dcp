/**
 * @file WorkerDirectory.cpp
 * @brief Master 侧 Worker route_key 快照目录实现（核心）
 */

#include "WorkerDirectory.h"

#include <algorithm>
#include <mutex>
#include <unordered_map>
#include <unordered_set>

#include "Protocol/ProtocolValidation.h"

namespace dcp {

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
        !std::all_of(snapshot.supportedRouteKeys.begin(), snapshot.supportedRouteKeys.end(), &IsValidRouteKey)) {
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

    state.revision = snapshot.revision;
    state.supportedRouteKeys = snapshot.supportedRouteKeys;
    state.activeTasks = snapshot.activeTasks;
    state.maxTasks = snapshot.maxTasks;
    state.updatedAt = std::chrono::steady_clock::now();
    state.hasSnapshot = true;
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

bool WorkerDirectory::IsFresh(const WorkerState& state, std::chrono::steady_clock::time_point now) const
{
    return state.hasSnapshot && now - state.updatedAt <= m_snapshotTtl;
}

bool WorkerDirectory::SnapshotsEqual(const WorkerState& state, const WorkerPluginSnapshot& snapshot)
{
    return state.supportedRouteKeys == snapshot.supportedRouteKeys && state.activeTasks == snapshot.activeTasks &&
           state.maxTasks == snapshot.maxTasks;
}

}  // namespace dcp
