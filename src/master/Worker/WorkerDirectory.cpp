#include "WorkerDirectory.h"

#include <algorithm>
#include <utility>

namespace dcp {
/** @brief 不透明容量令牌；计数只能经目录操作修改 */
class WorkerSlot
{
    friend class WorkerDirectory;
    friend struct WorkerLease;
    std::string endpoint;
    std::string instanceId;
    std::uint32_t capacity = 0;
    std::uint32_t active = 0;
};

WorkerDispatchTarget WorkerLease::Target() const
{
    return slot ? WorkerDispatchTarget{slot->endpoint, slot->instanceId} : WorkerDispatchTarget{};
}

WorkerDirectory::WorkerDirectory(std::chrono::milliseconds heartbeatTimeout) : m_heartbeatTimeout(heartbeatTimeout) {}
std::shared_ptr<WorkerSlot> WorkerDirectory::MakeWorkerSlot(const std::string& endpoint, const std::string& instanceId,
                                                            std::uint32_t capacity)
{
    auto slot = std::make_shared<WorkerSlot>();
    slot->endpoint = endpoint;
    slot->instanceId = instanceId;
    slot->capacity = capacity;
    return slot;
}

WorkerRegistrationChange WorkerDirectory::RegisterWorkerV2(const std::string& endpoint,
                                                           const std::string& workerInstanceId, std::uint32_t capacity,
                                                           WorkerServiceTimePoint now)
{
    if (endpoint.empty() || workerInstanceId.empty() || capacity == 0) {
        return {};
    }

    std::optional<WorkerSession> replacedSession;
    WorkerSession projectedSession;
    std::uint64_t projectionSequence = 0;
    auto workerIterator = m_workers.find(endpoint);
    if (workerIterator != m_workers.end() && workerIterator->second.instanceId == workerInstanceId) {
        WorkerState& state = workerIterator->second;
        state.lastHeartbeatAt = now;
        if (state.slot == nullptr) {
            state.slot = MakeWorkerSlot(endpoint, workerInstanceId, capacity);
        } else {
            state.slot->capacity = capacity;
        }
        return {{true, std::nullopt}, std::nullopt};
    }

    if (workerIterator != m_workers.end()) {
        replacedSession = WorkerSession{endpoint, workerIterator->second.instanceId};
        RemoveWorkerRoutes(workerIterator->second);
    }

    WorkerState state;
    state.instanceId = workerInstanceId;
    state.lastHeartbeatAt = now;
    state.slot = MakeWorkerSlot(endpoint, workerInstanceId, capacity);
    projectionSequence = ++m_projectionSequence;
    projectedSession = {endpoint, workerInstanceId};
    m_workers[endpoint] = std::move(state);

    return {{true, replacedSession}, WorkerProjection{projectedSession, projectionSequence, {}}};
}

bool WorkerDirectory::TouchWorker(const WorkerSession& session, WorkerServiceTimePoint now)
{
    const auto worker = m_workers.find(session.endpoint);
    if (worker == m_workers.end() || worker->second.instanceId != session.instanceId) {
        return false;
    }
    worker->second.lastHeartbeatAt = now;
    return true;
}

WorkerReportChange WorkerDirectory::ApplyPluginReport(const WorkerPluginReport& report, WorkerServiceTimePoint now)
{
    if (report.session.endpoint.empty() || report.session.instanceId.empty()) {
        return {{false, "Plugin 报告缺少 Worker 身份"}, std::nullopt};
    }

    std::map<PluginKey, std::string> namesByKey;
    for (const auto& plugin : report.plugins) {
        if (!IsValidPluginKey(plugin.key) || plugin.name.empty()) {
            return {{false, "Plugin 报告包含无效逻辑身份或名称"}, std::nullopt};
        }
        const auto [nameIterator, inserted] = namesByKey.emplace(plugin.key, plugin.name);
        if (!inserted && nameIterator->second != plugin.name) {
            return {{false, "同一 PluginKey 的名称不一致"}, std::nullopt};
        }
    }

    std::uint64_t projectionSequence = 0;
    WorkerSession projectedSession;
    std::vector<PluginInfo> projectedPlugins;
    const auto worker = m_workers.find(report.session.endpoint);
    if (worker == m_workers.end() || worker->second.instanceId != report.session.instanceId) {
        return {{false, "Worker 实例未注册或已被替换"}, std::nullopt};
    }

    for (const auto& [endpoint, state] : m_workers) {
        if (endpoint == report.session.endpoint || !state.hasPluginReport || IsExpired(state, now)) {
            continue;
        }
        for (const auto& existingPlugin : state.reportedPlugins) {
            const auto reportedName = namesByKey.find(existingPlugin.key);
            if (reportedName != namesByKey.end() && reportedName->second != existingPlugin.name) {
                return {{false, "同一 PluginKey 的名称不一致"}, std::nullopt};
            }
        }
    }

    WorkerState& state = worker->second;
    RemoveWorkerRoutes(state);
    state.reportedPlugins.clear();
    state.reportedPlugins.reserve(namesByKey.size());
    for (const auto& [key, name] : namesByKey) {
        state.reportedPlugins.push_back({key, name});
    }
    state.hasPluginReport = true;
    AddWorkerRoutes(state);
    projectionSequence = ++m_projectionSequence;
    projectedSession = report.session;
    projectedPlugins = state.reportedPlugins;

    return {{true, "Plugin 集合已应用"},
            WorkerProjection{projectedSession, projectionSequence, std::move(projectedPlugins)}};
}

std::variant<WorkerLease, ReserveFailure> WorkerDirectory::ReserveWorker(const execution_contract::RouteKey& routeKey,
                                                                         WorkerServiceTimePoint now)
{
    struct Candidate
    {
        std::shared_ptr<WorkerSlot> slot;
        std::uint32_t active = 0;
    };

    const auto bucketIterator = m_workersByRoute.find(routeKey);
    if (bucketIterator == m_workersByRoute.end()) {
        return std::variant<WorkerLease, ReserveFailure>{ReserveFailure::kNotFound};
    }

    WorkerRouteBucket& bucket = bucketIterator->second;
    std::vector<Candidate> minimumLoadCandidates;
    minimumLoadCandidates.reserve(bucket.workers.size());
    bool hasOnlineWorker = false;
    for (const auto& slot : bucket.workers) {
        const auto state = m_workers.find(slot->endpoint);
        if (state == m_workers.end() || state->second.slot != slot || IsExpired(state->second, now)) {
            continue;
        }
        hasOnlineWorker = true;
        const std::uint32_t active = slot->active;
        if (active >= slot->capacity) {
            continue;
        }
        if (minimumLoadCandidates.empty()) {
            minimumLoadCandidates.push_back({slot, active});
            continue;
        }
        const Candidate& minimum = minimumLoadCandidates.front();
        const std::uint64_t candidateLoad = static_cast<std::uint64_t>(active) * minimum.slot->capacity;
        const std::uint64_t minimumLoad = static_cast<std::uint64_t>(minimum.active) * slot->capacity;
        if (candidateLoad < minimumLoad) {
            minimumLoadCandidates.clear();
            minimumLoadCandidates.push_back({slot, active});
        } else if (candidateLoad == minimumLoad) {
            minimumLoadCandidates.push_back({slot, active});
        }
    }
    if (minimumLoadCandidates.empty()) {
        if (!hasOnlineWorker) {
            bucket.roundRobinCursor = 0;
        }
        return hasOnlineWorker ? std::variant<WorkerLease, ReserveFailure>{ReserveFailure::kUnavailable}
                               : std::variant<WorkerLease, ReserveFailure>{ReserveFailure::kNotFound};
    }

    const std::size_t selectedIndex = bucket.roundRobinCursor % minimumLoadCandidates.size();
    ++bucket.roundRobinCursor;
    std::shared_ptr<WorkerSlot> selectedSlot = minimumLoadCandidates[selectedIndex].slot;
    WorkerLease lease{std::move(selectedSlot)};
    ++lease.slot->active;
    return lease;
}

std::optional<WorkerProjection> WorkerDirectory::InvalidateSession(const WorkerDispatchTarget& target)
{
    std::optional<WorkerProjection> removedWorker;
    auto workerIterator = m_workers.find(target.endpoint);
    if (workerIterator != m_workers.end() && !target.workerInstanceId.empty() &&
        workerIterator->second.instanceId == target.workerInstanceId) {
        removedWorker = WorkerProjection{{target.endpoint, target.workerInstanceId}, ++m_projectionSequence, {}};
        RemoveWorkerRoutes(workerIterator->second);
        m_workers.erase(workerIterator);
    }
    return removedWorker;
}

std::size_t WorkerDirectory::WorkerCount() const
{
    return m_workers.size();
}

bool WorkerDirectory::HasWorker(const std::string& endpoint) const
{
    return m_workers.find(endpoint) != m_workers.end();
}

ModelLookupResult WorkerDirectory::ResolveModel(std::int64_t pluginId, WorkerServiceTimePoint now) const
{
    std::string routeKey;
    for (const auto& workerEntry : m_workers) {
        const WorkerState& state = workerEntry.second;
        if (!IsFresh(state, now)) {
            continue;
        }
        for (const auto& plugin : state.reportedPlugins) {
            if (plugin.key.type != PluginType::kModel || plugin.key.id != pluginId) {
                continue;
            }
            const std::string key = MakeRouteKey(plugin.key);
            if (routeKey.empty()) {
                routeKey = key;
            } else if (routeKey != key) {
                return {ModelLookupStatus::kConflict, ""};
            }
        }
    }
    if (routeKey.empty()) {
        return {ModelLookupStatus::kNotFound, ""};
    }
    return {ModelLookupStatus::kResolved, routeKey};
}

std::vector<PluginInfo> WorkerDirectory::ListPlugins(WorkerServiceTimePoint now) const
{
    std::map<PluginKey, std::string> namesByKey;
    for (const auto& [endpoint, state] : m_workers) {
        (void)endpoint;
        if (!state.hasPluginReport || IsExpired(state, now)) {
            continue;
        }
        for (const auto& plugin : state.reportedPlugins) {
            namesByKey.emplace(plugin.key, plugin.name);
        }
    }

    std::vector<PluginInfo> result;
    result.reserve(namesByKey.size());
    for (const auto& [key, name] : namesByKey) {
        result.push_back({key, name});
    }
    return result;
}

bool WorkerDirectory::IsFresh(const WorkerState& state, WorkerServiceTimePoint now) const
{
    if (m_heartbeatTimeout == std::chrono::milliseconds::max()) {
        return true;
    }
    return !HasElapsed(state.lastHeartbeatAt, m_heartbeatTimeout, now);
}

bool WorkerDirectory::IsExpired(const WorkerState& state, WorkerServiceTimePoint now) const
{
    return HasElapsed(state.lastHeartbeatAt, m_heartbeatTimeout, now);
}

bool WorkerDirectory::HasElapsed(WorkerServiceTimePoint start, std::chrono::milliseconds timeout,
                                 WorkerServiceTimePoint now)
{
    if (timeout < std::chrono::milliseconds::zero()) {
        return true;
    }
    constexpr auto kMaxComparableTimeout =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::duration::max());
    if (timeout > kMaxComparableTimeout) {
        return false;
    }
    return now - start > std::chrono::duration_cast<std::chrono::steady_clock::duration>(timeout);
}

std::vector<WorkerProjection> WorkerDirectory::ExpireSessions(WorkerServiceTimePoint now)
{
    std::vector<WorkerProjection> expiredWorkers;
    if (m_heartbeatTimeout == std::chrono::milliseconds::max()) {
        return expiredWorkers;
    }

    for (auto workerIterator = m_workers.begin(); workerIterator != m_workers.end();) {
        if (!IsExpired(workerIterator->second, now)) {
            ++workerIterator;
            continue;
        }
        expiredWorkers.push_back(
            WorkerProjection{{workerIterator->first, workerIterator->second.instanceId}, ++m_projectionSequence, {}});
        RemoveWorkerRoutes(workerIterator->second);
        workerIterator = m_workers.erase(workerIterator);
    }
    return expiredWorkers;
}

void WorkerDirectory::AddWorkerRoutes(const WorkerState& state)
{
    if (!state.hasPluginReport || state.slot == nullptr) {
        return;
    }
    for (const auto& plugin : state.reportedPlugins) {
        const auto routeKey = execution_contract::RouteKey::FromPluginKey(plugin.key);
        auto& workers = m_workersByRoute[routeKey].workers;
        const auto insertionPoint =
            std::lower_bound(workers.begin(), workers.end(), state.slot,
                             [](const std::shared_ptr<WorkerSlot>& left, const std::shared_ptr<WorkerSlot>& right) {
                                 return left->endpoint < right->endpoint;
                             });
        workers.insert(insertionPoint, state.slot);
    }
}

void WorkerDirectory::RemoveWorkerRoutes(const WorkerState& state)
{
    if (!state.hasPluginReport || state.slot == nullptr) {
        return;
    }
    for (const auto& plugin : state.reportedPlugins) {
        const auto routeKey = execution_contract::RouteKey::FromPluginKey(plugin.key);
        const auto bucket = m_workersByRoute.find(routeKey);
        if (bucket == m_workersByRoute.end()) {
            continue;
        }
        auto& workers = bucket->second.workers;
        workers.erase(std::remove(workers.begin(), workers.end(), state.slot), workers.end());
        if (workers.empty()) {
            m_workersByRoute.erase(bucket);
        }
    }
}

void WorkerDirectory::Release(const std::shared_ptr<WorkerSlot>& slot) noexcept
{
    if (slot && slot->active != 0) {
        --slot->active;
    }
}
}  // namespace dcp
