/**
 * @file WorkerService.cpp
 * @brief Master 侧 Worker 状态权威实现
 */

#include "WorkerService.h"

#include <algorithm>
#include <cstdint>
#include <map>
#include <mutex>
#include <unordered_map>
#include <utility>

#include "Log/Log.h"
#include "Protocol/ProtocolValidation.h"
#include "Runtime/RuntimeDb.h"

namespace dcp {
namespace {

std::shared_ptr<WorkerSlot> MakeWorkerSlot(const std::string& endpoint, const std::string& instanceId,
                                           std::uint32_t capacity)
{
    auto slot = std::make_shared<WorkerSlot>();
    slot->endpoint = endpoint;
    slot->instanceId = instanceId;
    slot->capacity = capacity;
    return slot;
}

}  // namespace

WorkerService::WorkerService(WorkerServiceOptions options, RuntimeDb& runtimeDb)
    : m_options(std::move(options)), m_runtimeDb(runtimeDb)
{
    if (!m_options.clockNow) {
        m_options.clockNow = []() { return std::chrono::steady_clock::now(); };
    }
}

bool WorkerService::Start()
{
    std::lock_guard<bthread::Mutex> lifecycleLock(m_lifecycleMutex);
    if (m_sweepStarted) {
        return true;
    }
    m_running.store(true, std::memory_order_release);
    if (bthread_start_background(&m_sweepBthread, nullptr, &WorkerService::ExpiryRoutine, this) != 0) {
        m_running.store(false, std::memory_order_release);
        return false;
    }
    m_sweepStarted = true;
    return true;
}

void WorkerService::Stop()
{
    std::lock_guard<bthread::Mutex> lifecycleLock(m_lifecycleMutex);
    if (!m_sweepStarted) {
        m_running.store(false, std::memory_order_release);
        return;
    }
    {
        std::lock_guard<bthread::Mutex> waitLock(m_waitMutex);
        m_running.store(false, std::memory_order_release);
    }
    m_waitCondition.notify_all();
    bthread_join(m_sweepBthread, nullptr);
    m_sweepStarted = false;
}

WorkerRegisterResult WorkerService::RegisterWorkerV2(const std::string& endpoint, const std::string& workerInstanceId,
                                                     std::uint32_t capacity)
{
    if (endpoint.empty() || workerInstanceId.empty() || capacity == 0) {
        return {};
    }

    std::optional<WorkerSession> replacedSession;
    WorkerSession projectedSession;
    std::uint64_t projectionSequence = 0;
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        auto workerIterator = m_workers.find(endpoint);
        if (workerIterator != m_workers.end() && workerIterator->second.instanceId == workerInstanceId) {
            WorkerState& state = workerIterator->second;
            state.lastHeartbeatAt = m_options.clockNow();
            if (state.slot == nullptr) {
                state.slot = MakeWorkerSlot(endpoint, workerInstanceId, capacity);
            } else {
                state.slot->capacity = capacity;
            }
            return {true, std::nullopt};
        }

        if (workerIterator != m_workers.end()) {
            replacedSession = WorkerSession{endpoint, workerIterator->second.instanceId};
            RemoveWorkerRoutesLocked(workerIterator->second);
        }

        WorkerState state;
        state.instanceId = workerInstanceId;
        state.lastHeartbeatAt = m_options.clockNow();
        state.slot = MakeWorkerSlot(endpoint, workerInstanceId, capacity);
        projectionSequence = ++m_projectionSequence;
        projectedSession = {endpoint, workerInstanceId};
        m_workers[endpoint] = std::move(state);
    }

    ProjectWorker(projectedSession, projectionSequence);
    return {true, replacedSession};
}

bool WorkerService::TouchWorker(const WorkerSession& session)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto worker = m_workers.find(session.endpoint);
    if (worker == m_workers.end() || worker->second.instanceId != session.instanceId) {
        return false;
    }
    worker->second.lastHeartbeatAt = m_options.clockNow();
    return true;
}

WorkerPluginReportResult WorkerService::ApplyPluginReport(const WorkerPluginReport& report)
{
    if (report.session.endpoint.empty() || report.session.instanceId.empty()) {
        return {false, "Plugin 报告缺少 Worker 身份"};
    }

    std::map<PluginKey, std::string> namesByKey;
    for (const auto& plugin : report.plugins) {
        if (!IsValidPluginKey(plugin.key) || plugin.name.empty()) {
            return {false, "Plugin 报告包含无效逻辑身份或名称"};
        }
        const auto [nameIterator, inserted] = namesByKey.emplace(plugin.key, plugin.name);
        if (!inserted && nameIterator->second != plugin.name) {
            return {false, "同一 PluginKey 的名称不一致"};
        }
    }

    std::uint64_t projectionSequence = 0;
    WorkerSession projectedSession;
    std::vector<PluginInfo> projectedPlugins;
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        const auto worker = m_workers.find(report.session.endpoint);
        if (worker == m_workers.end() || worker->second.instanceId != report.session.instanceId) {
            return {false, "Worker 实例未注册或已被替换"};
        }

        const auto now = m_options.clockNow();
        for (const auto& [endpoint, state] : m_workers) {
            if (endpoint == report.session.endpoint || !state.hasPluginReport || IsExpired(state, now)) {
                continue;
            }
            for (const auto& existingPlugin : state.reportedPlugins) {
                const auto reportedName = namesByKey.find(existingPlugin.key);
                if (reportedName != namesByKey.end() && reportedName->second != existingPlugin.name) {
                    return {false, "同一 PluginKey 的名称不一致"};
                }
            }
        }

        WorkerState& state = worker->second;
        RemoveWorkerRoutesLocked(state);
        state.reportedPlugins.clear();
        state.reportedPlugins.reserve(namesByKey.size());
        for (const auto& [key, name] : namesByKey) {
            state.reportedPlugins.push_back({key, name});
        }
        state.hasPluginReport = true;
        AddWorkerRoutesLocked(state);
        projectionSequence = ++m_projectionSequence;
        projectedSession = report.session;
        projectedPlugins = state.reportedPlugins;
    }

    // SQLite 投影必须在锁外执行；失败只 WARN，不得改变业务结果。
    ProjectPlugins(projectedSession, projectionSequence, projectedPlugins);
    return {true, "Plugin 集合已应用"};
}

ReserveResult WorkerService::ReserveWorker(const execution_contract::RouteKey& routeKey)
{
    struct Candidate
    {
        std::shared_ptr<WorkerSlot> slot;
        std::uint32_t active = 0;
    };

    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto now = m_options.clockNow();
    const auto bucketIterator = m_workersByRoute.find(routeKey);
    if (bucketIterator == m_workersByRoute.end()) {
        return ReserveResult{ReserveFailure::kNotFound};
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
        const std::uint32_t active = slot->active.load(std::memory_order_acquire);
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
        return hasOnlineWorker ? ReserveResult{ReserveFailure::kUnavailable} : ReserveResult{ReserveFailure::kNotFound};
    }

    const std::size_t selectedIndex = bucket.roundRobinCursor % minimumLoadCandidates.size();
    ++bucket.roundRobinCursor;
    std::shared_ptr<WorkerSlot> selectedSlot = minimumLoadCandidates[selectedIndex].slot;
    selectedSlot->active.fetch_add(1, std::memory_order_acq_rel);

    return ReserveResult{WorkerReservation(std::move(selectedSlot))};
}

bool WorkerService::InvalidateSession(const WorkerDispatchTarget& target)
{
    std::optional<RemovedWorker> removedWorker;
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        auto workerIterator = m_workers.find(target.endpoint);
        if (workerIterator != m_workers.end() && !target.workerInstanceId.empty() &&
            workerIterator->second.instanceId == target.workerInstanceId) {
            removedWorker = RemovedWorker{{target.endpoint, target.workerInstanceId}, ++m_projectionSequence};
            RemoveWorkerRoutesLocked(workerIterator->second);
            m_workers.erase(workerIterator);
        }
    }
    if (removedWorker.has_value()) {
        ProjectOffline(removedWorker->session, removedWorker->projectionSequence);
    }
    return removedWorker.has_value();
}

std::size_t WorkerService::ExpireSessions()
{
    std::vector<RemovedWorker> expiredWorkers;
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        expiredWorkers = RemoveExpiredWorkersLocked();
    }

    for (const auto& worker : expiredWorkers) {
        ProjectOffline(worker.session, worker.projectionSequence);
    }
    return expiredWorkers.size();
}

std::size_t WorkerService::WorkerCount() const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_workers.size();
}

bool WorkerService::HasWorker(const std::string& endpoint) const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_workers.find(endpoint) != m_workers.end();
}

ModelLookupResult WorkerService::ResolveModel(std::int64_t pluginId) const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto now = m_options.clockNow();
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

std::vector<PluginInfo> WorkerService::ListPlugins() const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto now = m_options.clockNow();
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

// ==================== 私有方法 ====================

bool WorkerService::IsFresh(const WorkerState& state, WorkerServiceTimePoint now) const
{
    if (m_options.heartbeatTimeout == std::chrono::milliseconds::max()) {
        return true;
    }
    return !HasElapsed(state.lastHeartbeatAt, m_options.heartbeatTimeout, now);
}

bool WorkerService::IsExpired(const WorkerState& state, WorkerServiceTimePoint now) const
{
    return HasElapsed(state.lastHeartbeatAt, m_options.heartbeatTimeout, now);
}

bool WorkerService::HasElapsed(WorkerServiceTimePoint start, std::chrono::milliseconds timeout,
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

void WorkerService::ProjectWorker(const WorkerSession& session, std::uint64_t sequence)
{
    WorkerRuntimeRow worker{session.endpoint, sequence};
    if (!m_runtimeDb.ProjectWorker(worker)) {
        WARNLOG("Worker 注册投影失败：%s", session.endpoint.c_str());
    }
}

void WorkerService::ProjectPlugins(const WorkerSession& session, std::uint64_t sequence,
                                   const std::vector<PluginInfo>& plugins)
{
    std::vector<PluginRuntimeRow> rows;
    rows.reserve(plugins.size());
    for (const auto& plugin : plugins) {
        rows.push_back({plugin.key.type, plugin.key.subtype, plugin.key.id, plugin.name});
    }

    if (!m_runtimeDb.ProjectPlugins({session.endpoint, sequence}, rows)) {
        WARNLOG("Worker Plugin 逻辑投影失败：%s", session.endpoint.c_str());
    }
}

void WorkerService::ProjectOffline(const WorkerSession& session, std::uint64_t sequence)
{
    WorkerRuntimeRow worker{session.endpoint, sequence};
    if (!m_runtimeDb.ProjectOffline(worker)) {
        WARNLOG("Worker 离线投影失败：%s", session.endpoint.c_str());
    }
}

std::vector<WorkerService::RemovedWorker> WorkerService::RemoveExpiredWorkersLocked()
{
    std::vector<RemovedWorker> expiredWorkers;
    if (m_options.heartbeatTimeout == std::chrono::milliseconds::max()) {
        return expiredWorkers;
    }

    const WorkerServiceTimePoint now = m_options.clockNow();
    for (auto workerIterator = m_workers.begin(); workerIterator != m_workers.end();) {
        if (!IsExpired(workerIterator->second, now)) {
            ++workerIterator;
            continue;
        }
        expiredWorkers.push_back(
            RemovedWorker{{workerIterator->first, workerIterator->second.instanceId}, ++m_projectionSequence});
        RemoveWorkerRoutesLocked(workerIterator->second);
        workerIterator = m_workers.erase(workerIterator);
    }
    return expiredWorkers;
}

void WorkerService::AddWorkerRoutesLocked(const WorkerState& state)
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

void WorkerService::RemoveWorkerRoutesLocked(const WorkerState& state)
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

void* WorkerService::ExpiryRoutine(void* argument)
{
    auto* service = static_cast<WorkerService*>(argument);
    while (service->m_running.load(std::memory_order_acquire)) {
        service->ExpireSessions();
        std::unique_lock<bthread::Mutex> waitLock(service->m_waitMutex);
        if (!service->m_running.load(std::memory_order_acquire)) {
            break;
        }
        service->m_waitCondition.wait_for(waitLock,
                                          static_cast<int64_t>(service->m_options.expirySweepInterval.count()) * 1000);
    }
    return nullptr;
}

}  // namespace dcp
