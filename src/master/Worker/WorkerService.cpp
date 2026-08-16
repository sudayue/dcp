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

std::shared_ptr<WorkerSlot> MakeWorkerSlot(const std::string& endpoint, const std::string& sessionId,
                                           std::uint32_t capacity)
{
    auto slot = std::make_shared<WorkerSlot>();
    slot->endpoint = endpoint;
    slot->sessionId = sessionId;
    slot->capacity = capacity;
    return slot;
}

}  // namespace

bool SnapshotApplyResult::IsAccepted() const
{
    return status == SnapshotApplyStatus::kApplied || status == SnapshotApplyStatus::kDuplicate;
}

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

WorkerRegisterResult WorkerService::RegisterWorkerV2(const std::string& endpoint, const std::string& workerSessionId,
                                                     std::uint32_t capacity)
{
    if (endpoint.empty() || workerSessionId.empty() || capacity == 0) {
        return {};
    }

    std::optional<WorkerSession> replacedSession;
    WorkerSession projectedSession;
    std::uint64_t projectionSequence = 0;
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        auto workerIterator = m_workers.find(endpoint);
        if (workerIterator != m_workers.end() && workerIterator->second.sessionId == workerSessionId) {
            WorkerState& state = workerIterator->second;
            state.reportedCapacity = capacity;
            state.lastHeartbeatAt = m_options.clockNow();
            state.usesV2Control = true;
            if (state.slot == nullptr) {
                state.slot = MakeWorkerSlot(endpoint, workerSessionId, capacity);
            } else {
                state.slot->capacity = capacity;
            }
            return {WorkerRegisterStatus::kAccepted, true, std::nullopt};
        }

        if (workerIterator != m_workers.end()) {
            replacedSession = WorkerSession{endpoint, workerIterator->second.sessionId};
        }

        WorkerState state;
        state.sessionId = workerSessionId;
        state.reportedCapacity = capacity;
        state.registeredAt = m_options.clockNow();
        state.lastHeartbeatAt = state.registeredAt;
        state.usesV2Control = true;
        state.slot = MakeWorkerSlot(endpoint, workerSessionId, capacity);
        projectionSequence = ++m_projectionSequence;
        projectedSession = {endpoint, workerSessionId};
        m_workers[endpoint] = std::move(state);
    }

    ProjectWorker(projectedSession, projectionSequence);
    return {WorkerRegisterStatus::kAccepted, true, replacedSession};
}

bool WorkerService::TouchWorker(const WorkerSession& session)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto worker = m_workers.find(session.endpoint);
    if (worker == m_workers.end() || worker->second.sessionId != session.sessionId || !worker->second.usesV2Control) {
        return false;
    }
    worker->second.lastHeartbeatAt = m_options.clockNow();
    return true;
}

WorkerPluginReportResult WorkerService::ApplyPluginReport(const WorkerPluginReport& report)
{
    if (report.session.endpoint.empty() || report.session.sessionId.empty()) {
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
        if (worker == m_workers.end() || worker->second.sessionId != report.session.sessionId ||
            !worker->second.usesV2Control) {
            return {false, "Worker 实例未注册或已被替换"};
        }

        const auto now = m_options.clockNow();
        for (const auto& [endpoint, state] : m_workers) {
            if (endpoint == report.session.endpoint || !state.usesV2Control || !state.hasPluginReport ||
                IsExpired(state, now)) {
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
        state.reportedPlugins.clear();
        state.reportedPlugins.reserve(namesByKey.size());
        for (const auto& [key, name] : namesByKey) {
            state.reportedPlugins.push_back({key, name});
        }
        state.hasPluginReport = true;
        projectionSequence = ++m_projectionSequence;
        projectedSession = report.session;
        projectedPlugins = state.reportedPlugins;
    }

    // SQLite 投影必须在锁外执行；失败只 WARN，不得改变业务结果。
    ProjectPlugins(projectedSession, projectionSequence, projectedPlugins);
    return {true, "Plugin 集合已应用"};
}

SnapshotApplyResult WorkerService::ApplySnapshot(const WorkerSnapshot& snapshot)
{
    if (snapshot.endpoint.empty() || snapshot.workerInstanceId.empty() || snapshot.revision == 0) {
        return {SnapshotApplyStatus::kInvalid, "快照缺少 Worker 身份或 revision"};
    }
    if (!std::all_of(snapshot.plugins.begin(), snapshot.plugins.end(), &WorkerService::IsValidPlugin)) {
        return {SnapshotApplyStatus::kInvalid, "快照包含无效插件描述"};
    }

    std::uint64_t projectionSequence = 0;
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        auto workerIterator = m_workers.find(snapshot.endpoint);
        if (workerIterator == m_workers.end()) {
            return {SnapshotApplyStatus::kUnregistered, "Worker 会话未注册"};
        }
        if (workerIterator->second.sessionId != snapshot.workerInstanceId) {
            return {SnapshotApplyStatus::kInstanceMismatch, "Worker 实例未注册或已被替换"};
        }
        if (HasModelConflict(snapshot)) {
            return {SnapshotApplyStatus::kConflict, "plugin_id 映射冲突"};
        }

        WorkerState& state = workerIterator->second;
        if (state.hasAcceptedSnapshot && snapshot.revision < state.revision) {
            return {SnapshotApplyStatus::kStale, "忽略旧 revision 快照"};
        }
        if (state.hasAcceptedSnapshot && snapshot.revision == state.revision) {
            if (SnapshotsEqual(state, snapshot)) {
                state.lastSnapshotAt = m_options.clockNow();
                return {SnapshotApplyStatus::kDuplicate, "重复快照"};
            }
            return {SnapshotApplyStatus::kConflict, "相同 revision 的快照内容不一致"};
        }

        state.revision = snapshot.revision;
        state.plugins = snapshot.plugins;
        state.lastSnapshotAt = m_options.clockNow();
        state.hasAcceptedSnapshot = true;
        projectionSequence = ++m_projectionSequence;
    }

    // SQLite I/O 不得占用 Worker 状态锁，也不得改变快照应用结果。
    ProjectLegacySnapshot(WorkerRuntimeRow{snapshot.endpoint, projectionSequence});
    return {SnapshotApplyStatus::kApplied, "快照已应用"};
}

std::uint64_t WorkerService::GetAcceptedSnapshotRevision(const std::string& endpoint) const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto worker = m_workers.find(endpoint);
    return worker == m_workers.end() || !worker->second.hasAcceptedSnapshot ? 0 : worker->second.revision;
}

WorkerReservationResult WorkerService::ReserveWorker(std::string_view routeKey)
{
    struct Candidate
    {
        std::shared_ptr<WorkerSlot> slot;
        std::uint32_t active = 0;
    };

    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto now = m_options.clockNow();
    std::vector<Candidate> candidates;
    bool routeExists = false;
    for (const auto& [endpoint, state] : m_workers) {
        (void)endpoint;
        if (!state.usesV2Control || !state.hasPluginReport || state.slot == nullptr || IsExpired(state, now)) {
            continue;
        }

        const bool declaresRoute =
            std::any_of(state.reportedPlugins.begin(), state.reportedPlugins.end(),
                        [routeKey](const PluginInfo& plugin) { return MakeRouteKey(plugin.key) == routeKey; });
        if (!declaresRoute) {
            continue;
        }
        routeExists = true;
        const std::uint32_t active = state.slot->active.load(std::memory_order_acquire);
        if (active < state.slot->capacity) {
            candidates.push_back({state.slot, active});
        }
    }
    if (candidates.empty()) {
        return {routeExists ? WorkerRouteSelectionStatus::kUnavailable : WorkerRouteSelectionStatus::kNotFound,
                std::nullopt};
    }

    std::sort(candidates.begin(), candidates.end(), [](const Candidate& left, const Candidate& right) {
        const std::uint64_t leftLoad = static_cast<std::uint64_t>(left.active) * right.slot->capacity;
        const std::uint64_t rightLoad = static_cast<std::uint64_t>(right.active) * left.slot->capacity;
        return leftLoad == rightLoad ? left.slot->endpoint < right.slot->endpoint : leftLoad < rightLoad;
    });
    const Candidate& minimumLoad = candidates.front();
    std::size_t equalLoadCount = 1;
    while (equalLoadCount < candidates.size()) {
        const Candidate& candidate = candidates[equalLoadCount];
        const std::uint64_t candidateLoad = static_cast<std::uint64_t>(candidate.active) * minimumLoad.slot->capacity;
        const std::uint64_t firstLoad = static_cast<std::uint64_t>(minimumLoad.active) * candidate.slot->capacity;
        if (candidateLoad != firstLoad) {
            break;
        }
        ++equalLoadCount;
    }

    std::size_t& cursor = m_roundRobinCursorByRoute[std::string(routeKey)];
    std::shared_ptr<WorkerSlot> selectedSlot = candidates[cursor % equalLoadCount].slot;
    ++cursor;
    selectedSlot->active.fetch_add(1, std::memory_order_acq_rel);

    WorkerReservationResult result;
    result.status = WorkerRouteSelectionStatus::kReady;
    result.reservation = WorkerReservation(std::move(selectedSlot));
    return result;
}

bool WorkerService::InvalidateSession(const WorkerDispatchTarget& target, const std::string& errorMessage)
{
    std::optional<RemovedWorker> removedWorker;
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        auto workerIterator = m_workers.find(target.endpoint);
        if (workerIterator != m_workers.end() && !target.workerSessionId.empty() &&
            workerIterator->second.sessionId == target.workerSessionId) {
            removedWorker = RemovedWorker{{target.endpoint, target.workerSessionId}, ++m_projectionSequence};
            m_workers.erase(workerIterator);
        }
    }
    if (removedWorker.has_value()) {
        ProjectOffline(removedWorker->session, removedWorker->projectionSequence);
    }
    (void)errorMessage;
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
        for (const auto& plugin : state.plugins) {
            if (plugin.kind != PluginKind::kModel || plugin.pluginId != pluginId) {
                continue;
            }
            if (routeKey.empty()) {
                routeKey = plugin.routeKey;
            } else if (routeKey != plugin.routeKey) {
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
        if (!state.usesV2Control || !state.hasPluginReport || IsExpired(state, now)) {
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
    if (!state.hasAcceptedSnapshot) {
        return false;
    }
    if (m_options.snapshotTtl == std::chrono::milliseconds::max()) {
        return true;
    }
    return !HasElapsed(state.lastSnapshotAt, m_options.snapshotTtl, now);
}

bool WorkerService::IsExpired(const WorkerState& state, WorkerServiceTimePoint now) const
{
    if (state.usesV2Control) {
        return HasElapsed(state.lastHeartbeatAt, m_options.snapshotTtl, now);
    }
    return state.hasAcceptedSnapshot ? HasElapsed(state.lastSnapshotAt, m_options.snapshotTtl, now)
                                     : HasElapsed(state.registeredAt, m_options.firstSnapshotGracePeriod, now);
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

bool WorkerService::SnapshotsEqual(const WorkerState& state, const WorkerSnapshot& snapshot)
{
    return state.plugins.size() == snapshot.plugins.size() &&
           std::equal(state.plugins.begin(), state.plugins.end(), snapshot.plugins.begin());
}

bool WorkerService::IsValidPlugin(const PluginView& plugin)
{
    // C09.1-01 起 PluginView 不再携带 model metadata，该校验由 WorkerReportRpc 边界完成
    return IsValidRouteKey(plugin.routeKey);
}

bool WorkerService::HasModelConflict(const WorkerSnapshot& snapshot) const
{
    // 调用方已持有 m_mutex，直接内联新鲜度判断避免重复加锁
    const auto now = m_options.clockNow();
    std::unordered_map<std::int64_t, std::string> modelOwners;
    for (const auto& workerEntry : m_workers) {
        if (workerEntry.first == snapshot.endpoint) {
            continue;
        }
        const WorkerState& state = workerEntry.second;
        if (!IsFresh(state, now)) {
            continue;
        }
        for (const auto& plugin : state.plugins) {
            if (plugin.kind == PluginKind::kModel) {
                modelOwners.emplace(plugin.pluginId, plugin.routeKey);
            }
        }
    }
    for (const auto& plugin : snapshot.plugins) {
        if (plugin.kind != PluginKind::kModel) {
            continue;
        }
        auto [ownerIterator, inserted] = modelOwners.emplace(plugin.pluginId, plugin.routeKey);
        if (!inserted && ownerIterator->second != plugin.routeKey) {
            return true;
        }
    }
    return false;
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

void WorkerService::ProjectLegacySnapshot(const WorkerRuntimeRow& worker)
{
    if (!m_runtimeDb.ProjectLegacySnapshot(worker)) {
        WARNLOG("Worker legacy Snapshot 投影失败：%s", worker.endpoint.c_str());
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
    if (m_options.snapshotTtl == std::chrono::milliseconds::max()) {
        return expiredWorkers;
    }

    const WorkerServiceTimePoint now = m_options.clockNow();
    for (auto workerIterator = m_workers.begin(); workerIterator != m_workers.end();) {
        if (!IsExpired(workerIterator->second, now)) {
            ++workerIterator;
            continue;
        }
        expiredWorkers.push_back(
            RemovedWorker{{workerIterator->first, workerIterator->second.sessionId}, ++m_projectionSequence});
        workerIterator = m_workers.erase(workerIterator);
    }
    return expiredWorkers;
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
