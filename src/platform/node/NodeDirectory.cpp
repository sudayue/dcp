
#include "NodeDirectory.h"

#include <algorithm>
#include <chrono>
#include <tuple>
#include <utility>

namespace dcp {
/** @brief 不透明容量令牌；计数只能经目录操作修改 */
class NodeSlot
{
    friend class NodeDirectory;
    friend class NodeLease;
    std::string m_endpoint;
    std::string m_instanceId;
    std::uint32_t m_capacity = 0;
    std::uint32_t m_active = 0;
    std::uint32_t m_computeCapacity = 0;
    std::uint32_t m_computeActive = 0;
};

/** @brief 一个插件代次的逻辑预留；新报告和迟到释放始终持有同一不可复用槽。 */
class NodePluginSlot
{
    friend class NodeDirectory;
    friend class NodeLease;
    PluginInstanceAdvertisement m_instance;
    std::string m_nodeInstanceId;
    std::size_t m_active = 0;
    std::size_t m_computeActive = 0;
};

NodeLease::NodeLease(std::shared_ptr<NodeSlot> slot, std::shared_ptr<NodePluginSlot> pluginSlot, bool compute) noexcept
    : m_slot(std::move(slot))
    , m_pluginSlot(std::move(pluginSlot))
    , m_compute(compute)
{
}

NodeDispatchTarget NodeLease::Target() const
{
    if (!m_slot || !m_pluginSlot) {
        return {};
    }
    return {
        m_slot->m_endpoint, m_slot->m_instanceId, m_pluginSlot->m_instance.advertisement.definition,
        m_pluginSlot->m_instance.instanceId, m_pluginSlot->m_instance.advertisement.capabilities
    };
}

NodeDirectory::NodeDirectory(std::chrono::milliseconds heartbeatTimeout)
    : m_heartbeatTimeout(heartbeatTimeout)
{
}
std::shared_ptr<NodeSlot> NodeDirectory::MakeWorkerSlot(
    const std::string& endpoint, const std::string& instanceId, std::uint32_t capacity, std::uint32_t computeCapacity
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
            slot->m_capacity = capacity;
            slot->m_computeCapacity = computeCapacity;
            return slot;
        }
    }
    auto slot = std::make_shared<NodeSlot>();
    slot->m_endpoint = endpoint;
    slot->m_instanceId = instanceId;
    slot->m_capacity = capacity;
    slot->m_computeCapacity = computeCapacity;
    m_nodeSlots[key] = slot;
    return slot;
}

NodeRegistrationChange NodeDirectory::RegisterNode(
    const std::string& endpoint, const std::string& nodeInstanceId, std::uint32_t capacity, NodeServiceTimePoint now,
    std::uint32_t computeCapacity
)
{
    if (endpoint.empty() || nodeInstanceId.empty() || capacity == 0 || computeCapacity == 0) {
        return {};
    }

    std::optional<NodeSessionIdentity> replacedSession;
    auto workerIterator = m_workers.find(endpoint);
    if (workerIterator != m_workers.end() && workerIterator->second.instanceId == nodeInstanceId) {
        WorkerState& state = workerIterator->second;
        const bool recovering = IsExpired(state, now);
        if (recovering) {
            // 失租期间其他节点可能已发布不相容合同，旧广告不能随登记或心跳复活。
            // 槽位及已有预留仍由原对象持有，完整新报告通过后才重新加入路由。
            RemoveWorkerRoutes(state);
            state.hasPluginReport = false;
            state.reportedInstances.clear();
            ++m_projectionSequence;
        }
        state.lastHeartbeatAt = now;
        const bool capacityChanged =
            state.slot->m_capacity != capacity || state.slot->m_computeCapacity != computeCapacity;
        state.slot->m_capacity = capacity;
        state.slot->m_computeCapacity = computeCapacity;
        return {{true, std::nullopt}, recovering || capacityChanged};
    }

    if (workerIterator != m_workers.end()) {
        replacedSession = NodeSessionIdentity{endpoint, workerIterator->second.instanceId};
    }
    WorkerState state;
    state.instanceId = nodeInstanceId;
    state.lastHeartbeatAt = now;
    state.slot = MakeWorkerSlot(endpoint, nodeInstanceId, capacity, computeCapacity);
    decltype(m_workers) prepared;
    prepared.emplace(endpoint, std::move(state));
    NodeRegistrationChange result{{true, std::move(replacedSession)}, true};
    m_workers.reserve(m_workers.size() + 1);
    workerIterator = m_workers.find(endpoint);
    if (workerIterator != m_workers.end()) {
        RemoveWorkerRoutes(workerIterator->second);
        m_workers.erase(workerIterator);
    }
    m_workers.insert(prepared.extract(prepared.begin()));
    ++m_projectionSequence;
    return result;
}

bool NodeDirectory::TouchNode(const NodeSessionIdentity& session, NodeServiceTimePoint now)
{
    const auto worker = m_workers.find(session.endpoint);
    if (worker == m_workers.end() || worker->second.instanceId != session.instanceId ||
        IsExpired(worker->second, now)) {
        return false;
    }
    worker->second.lastHeartbeatAt = now;
    return true;
}

NodePluginReportResult NodeDirectory::ApplyReleaseReport(const NodePluginReport& report, NodeServiceTimePoint now)
{
    const auto worker = m_workers.find(report.session.endpoint);
    if (worker == m_workers.end() || worker->second.instanceId != report.session.instanceId ||
        IsExpired(worker->second, now)) {
        return {false, "节点实例未登记、已经替换或已失租"};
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
    std::map<std::string, std::map<std::string, PluginDefinition, PluginVersionLess>> definitions;
    std::unordered_set<std::string> instanceIds;
    std::unordered_set<std::string> endpoints;
    std::vector<std::shared_ptr<NodePluginSlot>> prepared;
    for (const auto& instance : report.instances) {
        if (const auto error = instance.advertisement.Validate()) {
            return {false, *error};
        }
        if (instance.instanceId.empty() || instance.rpcEndpoint.empty() || instance.instanceName.empty() ||
            !instanceIds.insert(instance.instanceId).second || !endpoints.insert(instance.rpcEndpoint).second) {
            return {false, "节点报告的插件实例身份或端点为空、重复"};
        }
        const auto& definition = instance.advertisement.definition;
        const auto [found, inserted] =
            definitions[definition.release.pluginId].emplace(definition.release.version, definition);
        if (!inserted && !found->second.HasSameReleaseContract(definition)) {
            return {false, "同语义版本的发布文本或业务合同不一致"};
        }
        std::shared_ptr<NodePluginSlot> slot;
        const auto existingSlot = m_pluginSlots.find(instance.instanceId);
        if (existingSlot != m_pluginSlots.end()) {
            const auto previous = existingSlot->second.lock();
            if (previous) {
                const auto& old = previous->m_instance;
                if (old != instance || previous->m_nodeInstanceId != report.session.instanceId) {
                    return {false, "同一插件实例不能在线更换发布、能力或端点"};
                }
                slot = previous;
            }
        }
        if (!slot) {
            slot = std::make_shared<NodePluginSlot>();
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
            const auto incomingPlugin = definitions.find(definition.release.pluginId);
            if (incomingPlugin == definitions.end()) {
                continue;
            }
            const auto incoming = incomingPlugin->second.find(definition.release.version);
            if (incoming != incomingPlugin->second.end() && !incoming->second.HasSameReleaseContract(definition)) {
                return {false, "在线节点同语义版本的发布文本或业务合同不一致"};
            }
        }
    }
    return CommitReport(worker->second, std::move(prepared), report.reportSequence);
}

std::variant<NodeLease, ReserveFailure> NodeDirectory::ReserveNode(
    const PluginSelection& selection, std::size_t inputSize, NodeServiceTimePoint now
)
{
    const auto found = m_workersByRelease.find({selection.release.pluginId, selection.release.version});
    if (found == m_workersByRelease.end()) {
        return ReserveFailure::kNotFound;
    }
    std::vector<NodeLease> candidates;
    bool eligible = false;
    bool hasSessionCapacity = false;
    auto& bucket = found->second;
    for (const auto& node : bucket.workers) {
        const auto worker = m_workers.find(node->m_endpoint);
        if (worker == m_workers.end() || worker->second.slot != node || IsExpired(worker->second, now)) {
            continue;
        }
        for (const auto& plugin : worker->second.reportedInstances) {
            const auto& advertisement = plugin->m_instance.advertisement;
            if (!advertisement.Supports(selection, inputSize)) {
                continue;
            }
            eligible = true;
            if (node->m_active >= node->m_capacity || plugin->m_active >= advertisement.capabilities.maxLiveSessions) {
                continue;
            }
            hasSessionCapacity = true;
            const bool compute = FindPluginOperation(advertisement.definition.operations, selection.operation)->kind ==
                                 PluginOperationKind::kCompute;
            if (compute && (node->m_computeActive >= node->m_computeCapacity ||
                            plugin->m_computeActive >= advertisement.capabilities.maxRunning)) {
                continue;
            }
            if (!candidates.empty()) {
                const auto& minimum = candidates.front();
                // 先比较所选插件的实际执行占用，再比较节点，避免把任务堆到低容量实例。
                const auto active = compute ? plugin->m_computeActive : plugin->m_active;
                const auto capacity =
                    compute ? advertisement.capabilities.maxRunning : advertisement.capabilities.maxLiveSessions;
                const auto& minimumCapabilities = minimum.m_pluginSlot->m_instance.advertisement.capabilities;
                const auto minimumActive =
                    compute ? minimum.m_pluginSlot->m_computeActive : minimum.m_pluginSlot->m_active;
                const auto minimumCapacity =
                    compute ? minimumCapabilities.maxRunning : minimumCapabilities.maxLiveSessions;
                const auto load = static_cast<long double>(active) / capacity;
                const auto minimumLoad = static_cast<long double>(minimumActive) / minimumCapacity;
                if (load > minimumLoad) {
                    continue;
                }
                if (load < minimumLoad) {
                    candidates.clear();
                } else {
                    const auto nodeLoad = static_cast<long double>(compute ? node->m_computeActive : node->m_active) /
                                          (compute ? node->m_computeCapacity : node->m_capacity);
                    const auto minimumNodeLoad =
                        static_cast<long double>(compute ? minimum.m_slot->m_computeActive : minimum.m_slot->m_active) /
                        (compute ? minimum.m_slot->m_computeCapacity : minimum.m_slot->m_capacity);
                    if (nodeLoad > minimumNodeLoad) {
                        continue;
                    }
                    if (nodeLoad < minimumNodeLoad) {
                        candidates.clear();
                    }
                }
            }
            candidates.push_back(NodeLease(node, plugin, compute));
        }
    }
    if (candidates.empty()) {
        if (!eligible) {
            return ReserveFailure::kNotFound;
        }
        return hasSessionCapacity ? ReserveFailure::kUnavailable : ReserveFailure::kCapacity;
    }
    auto selected = std::move(candidates[bucket.roundRobinCursor++ % candidates.size()]);
    ++selected.m_slot->m_active;
    ++selected.m_pluginSlot->m_active;
    if (selected.m_compute) {
        ++selected.m_slot->m_computeActive;
        ++selected.m_pluginSlot->m_computeActive;
    }
    return selected;
}

NodeAdmission NodeDirectory::CheckAdmission(
    const PluginSelection& selection, std::size_t inputSize, NodeServiceTimePoint now
) const
{
    auto failure = NodeAdmissionFailure::kContractNotFound;
    const auto found = m_workersByRelease.find({selection.release.pluginId, selection.release.version});
    if (found == m_workersByRelease.end()) {
        return failure;
    }
    for (const auto& slot : found->second.workers) {
        const auto worker = m_workers.find(slot->m_endpoint);
        if (worker == m_workers.end() || worker->second.slot != slot || IsExpired(worker->second, now)) {
            continue;
        }
        for (const auto& plugin : worker->second.reportedInstances) {
            const auto& advertisement = plugin->m_instance.advertisement;
            auto matched = advertisement.definition.CheckCapabilities(
                advertisement.capabilities.enabledOperations, selection, inputSize
            );
            if (const auto* operation = std::get_if<const PluginOperation*>(&matched)) {
                return **operation;
            }
            switch (std::get<PluginCapabilityFailure>(matched)) {
                case PluginCapabilityFailure::kContractNotFound:
                    break;
                case PluginCapabilityFailure::kOperationDisabled:
                    failure = NodeAdmissionFailure::kOperationDisabled;
                    break;
                case PluginCapabilityFailure::kInputTooLarge:
                    failure = NodeAdmissionFailure::kCapacityUnsupported;
                    break;
            }
        }
    }
    return failure;
}

std::vector<PluginDefinition> NodeDirectory::ListPluginPublications(NodeServiceTimePoint now) const
{
    return ListDescriptors(now, false);
}

std::shared_ptr<const PluginReleaseSnapshot> NodeDirectory::FreezeReleases(NodeServiceTimePoint now) const
{
    PluginReleaseSnapshot releases;
    for (const auto& [pluginId, versions] : m_versions) {
        bool selected = false;
        for (auto version = versions.rbegin(); version != versions.rend() && !selected; ++version) {
            for (const auto& spelling : version->second) {
                const auto routes = m_workersByRelease.find({pluginId, spelling});
                if (routes == m_workersByRelease.end()) {
                    continue;
                }
                for (const auto& node : routes->second.workers) {
                    const auto worker = m_workers.find(node->m_endpoint);
                    if (worker == m_workers.end() || worker->second.slot != node || IsExpired(worker->second, now)) {
                        continue;
                    }
                    for (const auto& slot : worker->second.reportedInstances) {
                        const auto& release = slot->m_instance.advertisement.definition.release;
                        if (release.pluginId == pluginId && release.version == spelling) {
                            releases.emplace(pluginId, release);
                            selected = true;
                            break;
                        }
                    }
                    if (selected) {
                        break;
                    }
                }
                if (selected) {
                    break;
                }
            }
        }
    }
    if (!m_releaseSnapshot || *m_releaseSnapshot != releases) {
        m_releaseSnapshot = std::make_shared<const PluginReleaseSnapshot>(std::move(releases));
    }
    return m_releaseSnapshot;
}

std::variant<RootSelection, RootSelectionFailure> NodeDirectory::PreparePublicRoot(
    const std::string& pluginId, PayloadEncoding inputEncoding, std::size_t inputSize, std::size_t maxResultSize,
    NodeServiceTimePoint now
) const
{
    auto releases = FreezeReleases(now);
    const auto release = releases->find(pluginId);
    if (release == releases->end()) {
        return RootSelectionFailure::kReleaseNotFound;
    }
    const auto& routes = m_workersByRelease.at({pluginId, release->second.version});
    const PluginOperation* selected = nullptr;
    std::size_t budget = 0;
    for (const auto& node : routes.workers) {
        const auto worker = m_workers.find(node->m_endpoint);
        if (worker == m_workers.end() || worker->second.slot != node || IsExpired(worker->second, now)) {
            continue;
        }
        for (const auto& slot : worker->second.reportedInstances) {
            const auto& advertisement = slot->m_instance.advertisement;
            if (advertisement.definition.release != release->second) {
                continue;
            }
            if (!selected) {
                const PluginOperation* sole = nullptr;
                const PluginOperation* canonical = nullptr;
                bool multiple = false;
                for (const auto& operation : advertisement.definition.operations) {
                    if (operation.visibility != PluginOperationVisibility::kPublic) {
                        continue;
                    }
                    if (operation.name == "calculate") {
                        canonical = &operation;
                    }
                    if (sole) {
                        multiple = true;
                    } else {
                        sole = &operation;
                    }
                }
                const auto* operation = canonical;
                if (!operation && !multiple) {
                    operation = sole;
                }
                if (!operation) {
                    return RootSelectionFailure::kNoPublicOperation;
                }
                selected = operation;
            }
            for (const auto& capability : advertisement.capabilities.enabledOperations) {
                if (capability.operation == selected->name && inputSize <= capability.maxInputSize) {
                    budget = std::max(budget, std::min(maxResultSize, capability.maxResultSize));
                }
            }
        }
    }
    if (budget == 0) {
        return RootSelectionFailure::kCapacityUnsupported;
    }
    if (selected->inputEncoding != inputEncoding) {
        return RootSelectionFailure::kEncodingMismatch;
    }
    return RootSelection{std::move(releases), {release->second, selected->name}, *selected, budget};
}

std::vector<PluginDefinition> NodeDirectory::ListPublicPluginPublications(NodeServiceTimePoint now) const
{
    return ListDescriptors(now, true);
}

std::vector<PluginDefinition> NodeDirectory::ListDescriptors(NodeServiceTimePoint now, bool publicOnly) const
{
    using ProfileKey =
        std::tuple<std::string, std::string, std::size_t, std::size_t, std::size_t, std::size_t, std::size_t>;
    std::map<ProfileKey, PluginDefinition> profiles;
    for (const auto& [endpoint, state] : m_workers) {
        (void)endpoint;
        if (!state.hasPluginReport || IsExpired(state, now)) {
            continue;
        }
        for (const auto& plugin : state.reportedInstances) {
            const auto& descriptor = plugin->m_instance.advertisement.definition;
            const auto& limits = descriptor.limits;
            ProfileKey key{descriptor.release.pluginId, descriptor.release.version,
                           limits.maxRunning,           limits.maxQueued,
                           limits.maxQueuedSize,        limits.maxInputSize,
                           limits.maxResultSize};
            auto published = descriptor;
            const auto& enabled = plugin->m_instance.advertisement.capabilities.enabledOperations;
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
                        !FindPluginOperation(found->second.operations, operation.name)) {
                        found->second.operations.push_back(operation);
                    }
                }
            }
            if (!inserted && descriptor.displayName < found->second.displayName) {
                found->second.displayName = descriptor.displayName;
            }
        }
    }
    std::vector<PluginDefinition> result;
    result.reserve(profiles.size());
    for (auto& [key, descriptor] : profiles) {
        (void)key;
        result.push_back(std::move(descriptor));
    }
    return result;
}

std::optional<NodeSessionIdentity> NodeDirectory::InvalidateSession(const NodeDispatchTarget& target)
{
    std::optional<NodeSessionIdentity> removedWorker;
    auto workerIterator = m_workers.find(target.endpoint);
    if (workerIterator != m_workers.end() && !target.nodeInstanceId.empty() &&
        workerIterator->second.instanceId == target.nodeInstanceId) {
        removedWorker = NodeSessionIdentity{target.endpoint, target.nodeInstanceId};
        ++m_projectionSequence;
        RemoveWorkerRoutes(workerIterator->second);
        m_workers.erase(workerIterator);
    }
    return removedWorker;
}

std::vector<NodeSnapshot> NodeDirectory::CaptureSnapshot() const
{
    std::vector<NodeSnapshot> result;
    result.reserve(m_workers.size());
    for (const auto& [endpoint, state] : m_workers) {
        const bool online = state.hasPluginReport;
        std::vector<PluginInstanceAdvertisement> instances;
        if (online) {
            for (const auto& plugin : state.reportedInstances) {
                instances.push_back(plugin->m_instance);
            }
        }
        result.push_back({{endpoint, state.instanceId}, m_projectionSequence, std::move(instances), online});
    }
    return result;
}

std::size_t NodeDirectory::NodeCount() const
{
    return m_workers.size();
}

bool NodeDirectory::HasNode(const std::string& endpoint) const
{
    return m_workers.find(endpoint) != m_workers.end();
}

bool NodeDirectory::IsCurrent(const NodeSessionIdentity& session, NodeServiceTimePoint now) const
{
    const auto found = m_workers.find(session.endpoint);
    return found != m_workers.end() && found->second.instanceId == session.instanceId && !IsExpired(found->second, now);
}

bool NodeDirectory::IsExpired(const WorkerState& state, NodeServiceTimePoint now) const
{
    return HasElapsed(state.lastHeartbeatAt, m_heartbeatTimeout, now);
}

bool NodeDirectory::HasElapsed(NodeServiceTimePoint start, std::chrono::milliseconds timeout, NodeServiceTimePoint now)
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

std::vector<NodeSessionIdentity> NodeDirectory::ExpireSessions(NodeServiceTimePoint now)
{
    std::vector<NodeSessionIdentity> expiredWorkers;
    if (m_heartbeatTimeout == std::chrono::milliseconds::max()) {
        return expiredWorkers;
    }
    // 返回事件全部准备好后再撤销权威状态，避免分配失败丢失已移除会话的通知。
    for (const auto& [endpoint, state] : m_workers) {
        if (IsExpired(state, now)) {
            expiredWorkers.push_back({endpoint, state.instanceId});
        }
    }
    for (const auto& session : expiredWorkers) {
        const auto worker = m_workers.find(session.endpoint);
        RemoveWorkerRoutes(worker->second);
        m_workers.erase(worker);
        ++m_projectionSequence;
    }
    return expiredWorkers;
}

NodePluginReportResult NodeDirectory::CommitReport(
    WorkerState& state, std::vector<std::shared_ptr<NodePluginSlot>> instances, std::uint64_t reportSequence
)
{
    // 仅准备此节点旧/新报告涉及的发布桶和插件版本索引，不复制完整目录。
    decltype(m_workersByRelease) preparedRoutes;
    const auto prepareRoute = [&](const PluginRelease& release) -> WorkerRouteBucket& {
        const auto key = std::make_pair(release.pluginId, release.version);
        const auto current = m_workersByRelease.find(key);
        return preparedRoutes.emplace(key, current == m_workersByRelease.end() ? WorkerRouteBucket{} : current->second)
            .first->second;
    };
    for (const auto& plugin : state.reportedInstances) {
        auto& workers = prepareRoute(plugin->m_instance.advertisement.definition.release).workers;
        workers.erase(std::remove(workers.begin(), workers.end(), state.slot), workers.end());
    }
    for (const auto& plugin : instances) {
        auto& workers = prepareRoute(plugin->m_instance.advertisement.definition.release).workers;
        if (std::find(workers.begin(), workers.end(), state.slot) == workers.end()) {
            const auto insertion =
                std::lower_bound(workers.begin(), workers.end(), state.slot, [](const auto& left, const auto& right) {
                    return left->m_endpoint < right->m_endpoint;
                });
            workers.insert(insertion, state.slot);
        }
    }
    decltype(m_versions) preparedVersions;
    for (const auto& [release, bucket] : preparedRoutes) {
        const auto current = m_versions.find(release.first);
        auto& versions =
            preparedVersions
                .emplace(
                    release.first, current == m_versions.end() ? decltype(m_versions)::mapped_type{} : current->second
                )
                .first->second;
        if (bucket.workers.empty()) {
            const auto equivalent = versions.find(release.second);
            if (equivalent != versions.end()) {
                equivalent->second.erase(release.second);
                if (equivalent->second.empty()) {
                    versions.erase(equivalent);
                }
            }
        } else {
            versions[release.second].insert(release.second);
        }
    }
    decltype(m_pluginSlots) preparedSlots;
    for (const auto& slot : instances) {
        preparedSlots.emplace(slot->m_instance.instanceId, slot);
    }
    NodePluginReportResult result{true, "完整插件实例集合已应用"};
    m_pluginSlots.reserve(m_pluginSlots.size() + preparedSlots.size());

    // 下方只转移已分配节点或交换容器；共享槽不变，旧预留仍指向准确原实例。
    while (!preparedSlots.empty()) {
        auto slot = preparedSlots.begin();
        m_pluginSlots.erase(slot->first);
        m_pluginSlots.insert(preparedSlots.extract(slot));
    }
    while (!preparedRoutes.empty()) {
        auto prepared = preparedRoutes.begin();
        const auto current = m_workersByRelease.find(prepared->first);
        if (prepared->second.workers.empty()) {
            m_workersByRelease.erase(prepared->first);
            preparedRoutes.erase(prepared);
        } else if (current != m_workersByRelease.end()) {
            current->second.workers.swap(prepared->second.workers);
            preparedRoutes.erase(prepared);
        } else {
            m_workersByRelease.insert(preparedRoutes.extract(prepared));
        }
    }
    while (!preparedVersions.empty()) {
        auto prepared = preparedVersions.begin();
        const auto current = m_versions.find(prepared->first);
        if (prepared->second.empty()) {
            m_versions.erase(prepared->first);
            preparedVersions.erase(prepared);
        } else if (current != m_versions.end()) {
            current->second.swap(prepared->second);
            preparedVersions.erase(prepared);
        } else {
            m_versions.insert(preparedVersions.extract(prepared));
        }
    }
    state.reportedInstances.swap(instances);
    state.hasPluginReport = true;
    state.reportSequence = reportSequence;
    ++m_projectionSequence;
    return result;
}

void NodeDirectory::RemoveWorkerRoutes(const WorkerState& state)
{
    if (!state.hasPluginReport) {
        return;
    }
    // 直接使用索引中已拥有的键，撤销提交不再复制字符串或分配临时发布键。
    for (auto route = m_workersByRelease.begin(); route != m_workersByRelease.end();) {
        auto& workers = route->second.workers;
        workers.erase(std::remove(workers.begin(), workers.end(), state.slot), workers.end());
        if (!workers.empty()) {
            ++route;
            continue;
        }
        const auto& release = route->first;
        const auto versions = m_versions.find(release.first);
        if (versions != m_versions.end()) {
            const auto equivalent = versions->second.find(release.second);
            if (equivalent != versions->second.end()) {
                equivalent->second.erase(release.second);
                if (equivalent->second.empty()) {
                    versions->second.erase(equivalent);
                }
            }
            if (versions->second.empty()) {
                m_versions.erase(versions);
            }
        }
        route = m_workersByRelease.erase(route);
    }
}

void NodeDirectory::Release(NodeLease&& lease) noexcept
{
    if (!lease.m_slot || !lease.m_pluginSlot) {
        return;
    }
    if (lease.m_compute) {
        --lease.m_slot->m_computeActive;
        --lease.m_pluginSlot->m_computeActive;
    }
    --lease.m_slot->m_active;
    --lease.m_pluginSlot->m_active;
    lease.m_slot.reset();
    lease.m_pluginSlot.reset();
}

}  // namespace dcp
