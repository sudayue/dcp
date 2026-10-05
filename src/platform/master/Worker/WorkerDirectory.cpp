#include "WorkerDirectory.h"

#include <algorithm>
#include <tuple>
#include <utility>

namespace dcp {
/** @brief 不透明容量令牌；计数只能经目录操作修改 */
class WorkerSlot
{
    friend class WorkerDirectory;
    friend struct WorkerLease;
    std::string m_endpoint;
    std::string m_instanceId;
    std::uint32_t m_capacity = 0;
    std::uint32_t m_active = 0;
};

WorkerDispatchTarget WorkerLease::Target() const
{
    return slot ? WorkerDispatchTarget{slot->m_endpoint, slot->m_instanceId, descriptor} : WorkerDispatchTarget{};
}

WorkerDirectory::WorkerDirectory(std::chrono::milliseconds heartbeatTimeout)
    : m_heartbeatTimeout(heartbeatTimeout)
{
}
std::shared_ptr<WorkerSlot> WorkerDirectory::MakeWorkerSlot(
    const std::string& endpoint, const std::string& instanceId, std::uint32_t capacity
)
{
    auto slot = std::make_shared<WorkerSlot>();
    slot->m_endpoint = endpoint;
    slot->m_instanceId = instanceId;
    slot->m_capacity = capacity;
    return slot;
}

WorkerRegistrationChange WorkerDirectory::RegisterWorker(
    const std::string& endpoint, const std::string& workerInstanceId, std::uint32_t capacity, WorkerServiceTimePoint now
)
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
            state.slot->m_capacity = capacity;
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

WorkerReportChange WorkerDirectory::ApplyReleaseReport(const WorkerPluginReport& report, WorkerServiceTimePoint now)
{
    const auto worker = m_workers.find(report.session.endpoint);
    if (worker == m_workers.end() || worker->second.instanceId != report.session.instanceId) {
        return {{false, "Worker 实例未登记或已经替换"}, std::nullopt};
    }
    if (report.reportSequence == 0 || report.reportSequence <= worker->second.reportSequence) {
        return {{false, "插件报告源序号为零或已经过时"}, std::nullopt};
    }
    constexpr std::size_t kMaxProfiles = 4096;
    if (report.descriptors.size() > kMaxProfiles) {
        return {{false, "Worker 发布容量描述过多"}, std::nullopt};
    }
    std::map<std::pair<std::string, std::string>, PluginDescriptor> definitions;
    for (const auto& descriptor : report.descriptors) {
        if (const auto error = ValidatePluginDescriptor(descriptor)) {
            return {{false, *error}, std::nullopt};
        }
        const auto [found, inserted] =
            definitions.emplace(std::make_pair(descriptor.pluginId, descriptor.version), descriptor);
        if (!inserted && !IsSamePluginDefinition(found->second, descriptor)) {
            return {{false, "同一发布的摘要或业务合同不一致"}, std::nullopt};
        }
    }
    for (const auto& [endpoint, state] : m_workers) {
        (void)endpoint;
        if (!state.hasPluginReport || IsExpired(state, now)) {
            continue;
        }
        for (const auto& descriptor : state.reportedDescriptors) {
            const auto incoming = definitions.find({descriptor.pluginId, descriptor.version});
            if (incoming != definitions.end() && !IsSamePluginDefinition(incoming->second, descriptor)) {
                return {{false, "在线 Worker 的相同插件版本摘要或业务合同不一致"}, std::nullopt};
            }
        }
    }
    auto descriptors = report.descriptors;
    auto& state = worker->second;
    RemoveWorkerRoutes(state);
    state.reportedDescriptors = std::move(descriptors);
    state.hasPluginReport = true;
    state.reportSequence = report.reportSequence;
    AddWorkerRoutes(state);
    return {
        {true, "完整发布容量集合已应用"},
        WorkerProjection{report.session, ++m_projectionSequence, state.reportedDescriptors}
    };
}

std::variant<WorkerLease, ReserveFailure> WorkerDirectory::ReserveWorker(
    const PluginSelection& selection, std::size_t inputBytes, std::size_t maxResultBytes, WorkerServiceTimePoint now
)
{
    const auto found = m_workersByRelease.find({selection.pluginId, selection.version});
    if (found == m_workersByRelease.end() || maxResultBytes == 0) {
        return ReserveFailure::kNotFound;
    }
    struct Candidate
    {
        std::shared_ptr<WorkerSlot> slot;
        const PluginDescriptor* descriptor = nullptr;
    };
    std::vector<Candidate> candidates;
    bool hasEligibleWorker = false;
    auto& bucket = found->second;
    for (const auto& slot : bucket.workers) {
        const auto worker = m_workers.find(slot->m_endpoint);
        if (worker == m_workers.end() || worker->second.slot != slot || IsExpired(worker->second, now)) {
            continue;
        }
        const auto& profiles = worker->second.reportedDescriptors;
        const auto profile = std::find_if(profiles.begin(), profiles.end(), [&](const PluginDescriptor& descriptor) {
            return MatchesPlugin(descriptor, selection) && inputBytes <= descriptor.limits.maxInputBytes &&
                   maxResultBytes <= descriptor.limits.maxResultBytes;
        });
        if (profile == profiles.end()) {
            continue;
        }
        hasEligibleWorker = true;
        if (slot->m_active >= slot->m_capacity) {
            continue;
        }
        if (!candidates.empty()) {
            const auto& minimum = candidates.front().slot;
            const auto candidateLoad = static_cast<std::uint64_t>(slot->m_active) * minimum->m_capacity;
            const auto minimumLoad = static_cast<std::uint64_t>(minimum->m_active) * slot->m_capacity;
            if (candidateLoad > minimumLoad) {
                continue;
            }
            if (candidateLoad < minimumLoad) {
                candidates.clear();
            }
        }
        candidates.push_back({slot, &*profile});
    }
    if (candidates.empty()) {
        return hasEligibleWorker ? ReserveFailure::kUnavailable : ReserveFailure::kNotFound;
    }
    const auto& selected = candidates[bucket.roundRobinCursor++ % candidates.size()];
    WorkerLease lease{selected.slot, *selected.descriptor};
    ++lease.slot->m_active;
    return lease;
}

WorkerAdmission WorkerDirectory::CheckAdmission(
    const PluginSelection& selection, std::size_t inputBytes, std::size_t maxResultBytes, WorkerServiceTimePoint now
) const
{
    WorkerAdmission result;
    const auto found = m_workersByRelease.find({selection.pluginId, selection.version});
    if (found == m_workersByRelease.end()) {
        return result;
    }
    for (const auto& slot : found->second.workers) {
        const auto worker = m_workers.find(slot->m_endpoint);
        if (worker == m_workers.end() || worker->second.slot != slot || IsExpired(worker->second, now)) {
            continue;
        }
        for (const auto& descriptor : worker->second.reportedDescriptors) {
            if (!MatchesPlugin(descriptor, selection)) {
                continue;
            }
            result.knownRelease = true;
            if (inputBytes <= descriptor.limits.maxInputBytes && maxResultBytes > 0 &&
                maxResultBytes <= descriptor.limits.maxResultBytes) {
                const auto* operation = FindPluginOperation(descriptor, selection.operation);
                if (operation) {
                    result.outputSchema = operation->output;
                    return result;
                }
            }
        }
    }
    return result;
}

std::vector<PluginDescriptor> WorkerDirectory::ListPluginDescriptors(WorkerServiceTimePoint now) const
{
    using ProfileKey = std::tuple<
        std::string, std::string, std::string, std::size_t, std::size_t, std::size_t, std::size_t, std::size_t>;
    std::map<ProfileKey, PluginDescriptor> profiles;
    for (const auto& [endpoint, state] : m_workers) {
        (void)endpoint;
        if (!state.hasPluginReport || IsExpired(state, now)) {
            continue;
        }
        for (const auto& descriptor : state.reportedDescriptors) {
            const auto& limits = descriptor.limits;
            ProfileKey key{descriptor.pluginId, descriptor.version,    descriptor.packageDigest, limits.maxRunning,
                           limits.maxQueued,    limits.maxQueuedBytes, limits.maxInputBytes,     limits.maxResultBytes};
            const auto [found, inserted] = profiles.emplace(std::move(key), descriptor);
            if (!inserted && descriptor.displayName < found->second.displayName) {
                found->second.displayName = descriptor.displayName;
            }
        }
    }
    std::vector<PluginDescriptor> result;
    result.reserve(profiles.size());
    for (auto& [key, descriptor] : profiles) {
        (void)key;
        result.push_back(std::move(descriptor));
    }
    return result;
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

std::vector<WorkerProjection> WorkerDirectory::CaptureProjection() const
{
    std::vector<WorkerProjection> result;
    result.reserve(m_workers.size());
    for (const auto& [endpoint, state] : m_workers) {
        const bool online = state.hasPluginReport;
        result.push_back(
            {{endpoint, state.instanceId},
             m_projectionSequence,
             online ? state.reportedDescriptors : std::vector<PluginDescriptor>{},
             online}
        );
    }
    return result;
}

std::size_t WorkerDirectory::WorkerCount() const
{
    return m_workers.size();
}

bool WorkerDirectory::HasWorker(const std::string& endpoint) const
{
    return m_workers.find(endpoint) != m_workers.end();
}

bool WorkerDirectory::IsExpired(const WorkerState& state, WorkerServiceTimePoint now) const
{
    return HasElapsed(state.lastHeartbeatAt, m_heartbeatTimeout, now);
}

bool WorkerDirectory::HasElapsed(
    WorkerServiceTimePoint start, std::chrono::milliseconds timeout, WorkerServiceTimePoint now
)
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
            WorkerProjection{{workerIterator->first, workerIterator->second.instanceId}, ++m_projectionSequence, {}}
        );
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

    for (const auto& descriptor : state.reportedDescriptors) {
        auto& workers = m_workersByRelease[{descriptor.pluginId, descriptor.version}].workers;
        if (std::find(workers.begin(), workers.end(), state.slot) != workers.end()) {
            continue;
        }
        const auto insertion = std::lower_bound(
            workers.begin(), workers.end(), state.slot,
            [](const std::shared_ptr<WorkerSlot>& left, const std::shared_ptr<WorkerSlot>& right) {
                return left->m_endpoint < right->m_endpoint;
            }
        );
        workers.insert(insertion, state.slot);
    }
}

void WorkerDirectory::RemoveWorkerRoutes(const WorkerState& state)
{
    if (!state.hasPluginReport || state.slot == nullptr) {
        return;
    }

    for (const auto& descriptor : state.reportedDescriptors) {
        const auto found = m_workersByRelease.find({descriptor.pluginId, descriptor.version});
        if (found == m_workersByRelease.end()) {
            continue;
        }
        auto& workers = found->second.workers;
        workers.erase(std::remove(workers.begin(), workers.end(), state.slot), workers.end());
        if (workers.empty()) {
            m_workersByRelease.erase(found);
        }
    }
}

void WorkerDirectory::Release(const std::shared_ptr<WorkerSlot>& slot) noexcept
{
    if (slot && slot->m_active != 0) {
        --slot->m_active;
    }
}
}  // namespace dcp
