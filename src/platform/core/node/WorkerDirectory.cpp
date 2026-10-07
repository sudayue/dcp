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

/** @brief 一个插件代次的逻辑预留；新报告和迟到释放始终持有同一不可复用槽。 */
class WorkerPluginSlot
{
    friend class WorkerDirectory;
    friend struct WorkerLease;
    PluginInstanceAdvertisement m_instance;
    std::string m_nodeInstanceId;
    std::size_t m_active = 0;
};

WorkerDispatchTarget WorkerLease::Target() const
{
    if (!slot || !pluginSlot) {
        return {};
    }
    return {
        slot->m_endpoint, slot->m_instanceId, pluginSlot->m_instance.advertisement.definition,
        pluginSlot->m_instance.instanceId, pluginSlot->m_instance.rpcEndpoint
    };
}

WorkerDirectory::WorkerDirectory(std::chrono::milliseconds heartbeatTimeout)
    : m_heartbeatTimeout(heartbeatTimeout)
{
}
std::shared_ptr<WorkerSlot> WorkerDirectory::MakeWorkerSlot(
    const std::string& endpoint, const std::string& instanceId, std::uint32_t capacity
)
{
    const auto key = std::make_pair(endpoint, instanceId);
    for (auto current = m_nodeSlots.begin(); current != m_nodeSlots.end();) {
        if (current->second.expired()) {
            current = m_nodeSlots.erase(current);
        } else {
            ++current;
        }
    }
    const auto existing = m_nodeSlots.find(key);
    if (existing != m_nodeSlots.end()) {
        if (auto slot = existing->second.lock()) {
            return slot;
        }
    }
    auto slot = std::make_shared<WorkerSlot>();
    slot->m_endpoint = endpoint;
    slot->m_instanceId = instanceId;
    slot->m_capacity = capacity;
    m_nodeSlots[key] = slot;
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
    auto workerIterator = m_workers.find(endpoint);
    if (workerIterator != m_workers.end() && workerIterator->second.instanceId == workerInstanceId) {
        WorkerState& state = workerIterator->second;
        state.lastHeartbeatAt = now;
        if (state.slot == nullptr) {
            state.slot = MakeWorkerSlot(endpoint, workerInstanceId, capacity);
        } else {
            state.slot->m_capacity = capacity;
        }
        return {{true, std::nullopt}, false};
    }

    if (workerIterator != m_workers.end()) {
        replacedSession = WorkerSession{endpoint, workerIterator->second.instanceId};
        RemoveWorkerRoutes(workerIterator->second);
    }

    WorkerState state;
    state.instanceId = workerInstanceId;
    state.lastHeartbeatAt = now;
    state.slot = MakeWorkerSlot(endpoint, workerInstanceId, capacity);
    ++m_projectionSequence;
    m_workers[endpoint] = std::move(state);

    return {{true, replacedSession}, true};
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

WorkerPluginReportResult WorkerDirectory::ApplyReleaseReport(
    const WorkerPluginReport& report, WorkerServiceTimePoint now
)
{
    const auto worker = m_workers.find(report.session.endpoint);
    if (worker == m_workers.end() || worker->second.instanceId != report.session.instanceId) {
        return {false, "节点实例未登记或已经替换"};
    }
    if (report.reportSequence == 0 || report.reportSequence <= worker->second.reportSequence) {
        return {false, "插件报告源序号为零或已经过时"};
    }
    if (report.instances.size() > 4096) {
        return {false, "节点插件实例超过4096个"};
    }
    for (auto current = m_pluginSlots.begin(); current != m_pluginSlots.end();) {
        if (current->second.expired()) {
            current = m_pluginSlots.erase(current);
        } else {
            ++current;
        }
    }
    std::map<std::pair<std::string, std::string>, PluginDescriptor> definitions;
    std::unordered_set<std::string> instanceIds;
    std::unordered_set<std::string> endpoints;
    std::vector<std::shared_ptr<WorkerPluginSlot>> prepared;
    for (const auto& instance : report.instances) {
        if (const auto error = ValidatePluginAdvertisement(instance.advertisement)) {
            return {false, *error};
        }
        if (instance.instanceId.empty() || instance.rpcEndpoint.empty() || instance.instanceName.empty() ||
            !instanceIds.insert(instance.instanceId).second || !endpoints.insert(instance.rpcEndpoint).second) {
            return {false, "节点报告的插件实例身份或端点为空、重复"};
        }
        const auto& definition = instance.advertisement.definition;
        const auto [found, inserted] =
            definitions.emplace(std::make_pair(definition.pluginId, definition.version), definition);
        if (!inserted && !IsSamePluginDefinition(found->second, definition)) {
            return {false, "同一发布的摘要或业务合同不一致"};
        }
        std::shared_ptr<WorkerPluginSlot> slot;
        const auto existingSlot = m_pluginSlots.find(instance.instanceId);
        if (existingSlot != m_pluginSlots.end()) {
            const auto previous = existingSlot->second.lock();
            if (previous) {
                const auto& old = previous->m_instance;
                if (old.rpcEndpoint != instance.rpcEndpoint || old.instanceName != instance.instanceName ||
                    !(old.advertisement == instance.advertisement) ||
                    previous->m_nodeInstanceId != report.session.instanceId) {
                    return {false, "同一插件实例不能在线更换发布、能力或端点"};
                }
                slot = previous;
            }
        }
        if (!slot) {
            slot = std::make_shared<WorkerPluginSlot>();
            slot->m_instance = instance;
            slot->m_nodeInstanceId = report.session.instanceId;
        }
        prepared.push_back(std::move(slot));
    }
    for (const auto& [endpoint, state] : m_workers) {
        if (!state.hasPluginReport || IsExpired(state, now)) {
            continue;
        }
        for (const auto& slot : state.reportedInstances) {
            const auto& instance = slot->m_instance;
            if (endpoint != report.session.endpoint && instanceIds.count(instance.instanceId) != 0) {
                return {false, "同一插件进程不能同时归属两个节点"};
            }
            const auto& definition = instance.advertisement.definition;
            const auto incoming = definitions.find({definition.pluginId, definition.version});
            if (incoming != definitions.end() && !IsSamePluginDefinition(incoming->second, definition)) {
                return {false, "在线节点的相同插件版本摘要或业务合同不一致"};
            }
        }
    }
    for (const auto& slot : prepared) {
        m_pluginSlots[slot->m_instance.instanceId] = slot;
    }
    auto& state = worker->second;
    RemoveWorkerRoutes(state);
    state.reportedInstances = std::move(prepared);
    state.hasPluginReport = true;
    state.reportSequence = report.reportSequence;
    AddWorkerRoutes(state);
    ++m_projectionSequence;
    return {true, "完整插件实例集合已应用"};
}

std::variant<WorkerLease, ReserveFailure> WorkerDirectory::ReserveWorker(
    const PluginSelection& selection, std::size_t inputBytes, std::size_t maxResultBytes, WorkerServiceTimePoint now
)
{
    const auto found = m_workersByRelease.find({selection.pluginId, selection.version});
    if (found == m_workersByRelease.end() || maxResultBytes == 0) {
        return ReserveFailure::kNotFound;
    }
    std::vector<WorkerLease> candidates;
    bool eligible = false;
    auto& bucket = found->second;
    for (const auto& node : bucket.workers) {
        const auto worker = m_workers.find(node->m_endpoint);
        if (worker == m_workers.end() || worker->second.slot != node || IsExpired(worker->second, now)) {
            continue;
        }
        for (const auto& plugin : worker->second.reportedInstances) {
            const auto& advertisement = plugin->m_instance.advertisement;
            if (!MatchesPluginAdvertisement(advertisement, selection, inputBytes, maxResultBytes)) {
                continue;
            }
            eligible = true;
            if (node->m_active >= node->m_capacity || plugin->m_active >= advertisement.maxLiveSessions) {
                continue;
            }
            if (!candidates.empty()) {
                const auto& minimum = candidates.front();
                const auto load = static_cast<std::uint64_t>(node->m_active) * minimum.slot->m_capacity;
                const auto minimumLoad = static_cast<std::uint64_t>(minimum.slot->m_active) * node->m_capacity;
                if (load > minimumLoad) {
                    continue;
                }
                if (load < minimumLoad) {
                    candidates.clear();
                }
            }
            candidates.push_back({node, plugin});
        }
    }
    if (candidates.empty()) {
        return eligible ? ReserveFailure::kUnavailable : ReserveFailure::kNotFound;
    }
    auto selected = candidates[bucket.roundRobinCursor++ % candidates.size()];
    ++selected.slot->m_active;
    ++selected.pluginSlot->m_active;
    return selected;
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
        for (const auto& plugin : worker->second.reportedInstances) {
            const auto& advertisement = plugin->m_instance.advertisement;
            if (!MatchesPlugin(advertisement.definition, selection)) {
                continue;
            }
            result.knownRelease = true;
            if (MatchesPluginAdvertisement(advertisement, selection, inputBytes, maxResultBytes)) {
                const auto* operation = FindPluginOperation(advertisement.definition, selection.operation);
                result.outputSchema = operation->output;
                result.operation = *operation;
                return result;
            }
        }
    }
    return result;
}

std::optional<std::string> WorkerDirectory::ResolveDataProducer(
    const std::string& nodeInstanceId, const std::string& producerInstanceId, WorkerServiceTimePoint now
) const
{
    for (const auto& [endpoint, node] : m_workers) {
        if (node.instanceId != nodeInstanceId || IsExpired(node, now)) {
            continue;
        }
        if (producerInstanceId == nodeInstanceId) {
            return endpoint;
        }
        for (const auto& slot : node.reportedInstances) {
            if (slot->m_instance.instanceId == producerInstanceId) {
                return slot->m_instance.rpcEndpoint;
            }
        }
    }
    return std::nullopt;
}

std::vector<PluginDescriptor> WorkerDirectory::ListPluginDescriptors(WorkerServiceTimePoint now) const
{
    return ListDescriptors(now, false);
}

std::vector<PluginDescriptor> WorkerDirectory::ListPublicPluginDescriptors(WorkerServiceTimePoint now) const
{
    return ListDescriptors(now, true);
}

std::vector<PluginDescriptor> WorkerDirectory::ListDescriptors(WorkerServiceTimePoint now, bool publicOnly) const
{
    using ProfileKey = std::tuple<
        std::string, std::string, std::string, std::size_t, std::size_t, std::size_t, std::size_t, std::size_t>;
    std::map<ProfileKey, PluginDescriptor> profiles;
    for (const auto& [endpoint, state] : m_workers) {
        (void)endpoint;
        if (!state.hasPluginReport || IsExpired(state, now)) {
            continue;
        }
        for (const auto& plugin : state.reportedInstances) {
            const auto& descriptor = plugin->m_instance.advertisement.definition;
            const auto& limits = descriptor.limits;
            ProfileKey key{descriptor.pluginId, descriptor.version,    descriptor.packageDigest, limits.maxRunning,
                           limits.maxQueued,    limits.maxQueuedBytes, limits.maxInputBytes,     limits.maxResultBytes};
            auto published = descriptor;
            const auto& enabled = plugin->m_instance.advertisement.enabledOperations;
            if (publicOnly) {
                published.operations.erase(
                    std::remove_if(
                        published.operations.begin(), published.operations.end(),
                        [&](const auto& operation) {
                            return operation.visibility != PluginOperationVisibility::kPublic ||
                                   std::none_of(enabled.begin(), enabled.end(), [&](const auto& capability) {
                                       return capability.operation == operation.name;
                                   });
                        }
                    ),
                    published.operations.end()
                );
                if (published.operations.empty()) {
                    continue;
                }
            }
            const auto [found, inserted] = profiles.emplace(std::move(key), std::move(published));
            if (publicOnly && !inserted) {
                for (const auto& operation : descriptor.operations) {
                    if (operation.visibility == PluginOperationVisibility::kPublic &&
                        std::any_of(
                            enabled.begin(), enabled.end(),
                            [&](const auto& capability) { return capability.operation == operation.name; }
                        ) &&
                        !FindPluginOperation(found->second, operation.name)) {
                        found->second.operations.push_back(operation);
                    }
                }
            }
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

std::optional<WorkerSession> WorkerDirectory::InvalidateSession(const WorkerDispatchTarget& target)
{
    std::optional<WorkerSession> removedWorker;
    auto workerIterator = m_workers.find(target.endpoint);
    if (workerIterator != m_workers.end() && !target.workerInstanceId.empty() &&
        workerIterator->second.instanceId == target.workerInstanceId) {
        removedWorker = WorkerSession{target.endpoint, target.workerInstanceId};
        ++m_projectionSequence;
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
        std::vector<PluginDescriptor> descriptors;
        if (online) {
            for (const auto& plugin : state.reportedInstances) {
                auto descriptor = plugin->m_instance.advertisement.definition;
                descriptors.push_back(std::move(descriptor));
            }
        }
        result.push_back({{endpoint, state.instanceId}, m_projectionSequence, std::move(descriptors), online});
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

bool WorkerDirectory::IsCurrent(const WorkerSession& session, WorkerServiceTimePoint now) const
{
    const auto found = m_workers.find(session.endpoint);
    return found != m_workers.end() && found->second.instanceId == session.instanceId && !IsExpired(found->second, now);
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

std::vector<WorkerSession> WorkerDirectory::ExpireSessions(WorkerServiceTimePoint now)
{
    std::vector<WorkerSession> expiredWorkers;
    if (m_heartbeatTimeout == std::chrono::milliseconds::max()) {
        return expiredWorkers;
    }

    for (auto workerIterator = m_workers.begin(); workerIterator != m_workers.end();) {
        if (!IsExpired(workerIterator->second, now)) {
            ++workerIterator;
            continue;
        }
        expiredWorkers.push_back({workerIterator->first, workerIterator->second.instanceId});
        ++m_projectionSequence;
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

    for (const auto& plugin : state.reportedInstances) {
        const auto& descriptor = plugin->m_instance.advertisement.definition;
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

    for (const auto& plugin : state.reportedInstances) {
        const auto& descriptor = plugin->m_instance.advertisement.definition;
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

void WorkerDirectory::Release(const WorkerLease& lease) noexcept
{
    if (lease.slot && lease.slot->m_active != 0) {
        --lease.slot->m_active;
    }
    if (lease.pluginSlot && lease.pluginSlot->m_active != 0) {
        --lease.pluginSlot->m_active;
    }
}
}  // namespace dcp
