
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
    friend struct NodeLease;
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
    friend struct NodeLease;
    PluginInstanceAdvertisement m_instance;
    std::string m_nodeInstanceId;
    std::size_t m_active = 0;
    std::size_t m_computeActive = 0;
};

NodeDispatchTarget NodeLease::Target() const
{
    if (!slot || !pluginSlot) {
        return {};
    }
    return {
        slot->m_endpoint, slot->m_instanceId, pluginSlot->m_instance.advertisement.definition,
        pluginSlot->m_instance.instanceId, pluginSlot->m_instance.rpcEndpoint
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
        state.lastHeartbeatAt = now;
        const bool capacityChanged =
            !state.slot || state.slot->m_capacity != capacity || state.slot->m_computeCapacity != computeCapacity;
        if (state.slot == nullptr) {
            state.slot = MakeWorkerSlot(endpoint, nodeInstanceId, capacity, computeCapacity);
        } else {
            state.slot->m_capacity = capacity;
            state.slot->m_computeCapacity = computeCapacity;
        }
        return {{true, std::nullopt}, capacityChanged};
    }

    if (workerIterator != m_workers.end()) {
        replacedSession = NodeSessionIdentity{endpoint, workerIterator->second.instanceId};
        RemoveWorkerRoutes(workerIterator->second);
    }

    WorkerState state;
    state.instanceId = nodeInstanceId;
    state.lastHeartbeatAt = now;
    state.slot = MakeWorkerSlot(endpoint, nodeInstanceId, capacity, computeCapacity);
    ++m_projectionSequence;
    m_workers[endpoint] = std::move(state);

    return {{true, replacedSession}, true};
}

bool NodeDirectory::TouchNode(const NodeSessionIdentity& session, NodeServiceTimePoint now)
{
    const auto worker = m_workers.find(session.endpoint);
    if (worker == m_workers.end() || worker->second.instanceId != session.instanceId) {
        return false;
    }
    worker->second.lastHeartbeatAt = now;
    return true;
}

NodePluginReportResult NodeDirectory::ApplyReleaseReport(const NodePluginReport& report, NodeServiceTimePoint now)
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

std::variant<NodeLease, ReserveFailure> NodeDirectory::ReserveNode(
    const PluginSelection& selection, std::size_t inputSize, std::size_t maxResultSize, NodeServiceTimePoint now
)
{
    return Reserve(selection, inputSize, maxResultSize, now, ResultBudgetRule::kRequireFullBudget);
}
std::variant<NodeLease, ReserveFailure> NodeDirectory::ReserveChildNode(
    const PluginSelection& selection, std::size_t inputSize, std::size_t maxResultSize, NodeServiceTimePoint now
)
{
    return Reserve(selection, inputSize, maxResultSize, now, ResultBudgetRule::kLimitToCapability);
}
std::variant<NodeLease, ReserveFailure> NodeDirectory::Reserve(
    const PluginSelection& selection, std::size_t inputSize, std::size_t maxResultSize, NodeServiceTimePoint now,
    ResultBudgetRule budgetRule
)
{
    const auto found = m_workersByRelease.find({selection.release.pluginId, selection.release.version});
    if (found == m_workersByRelease.end() || maxResultSize == 0) {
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
            auto effectiveResultSize = maxResultSize;
            if (budgetRule == ResultBudgetRule::kLimitToCapability) {
                const auto& enabled = advertisement.capabilities.enabledOperations;
                const auto capability = std::find_if(enabled.begin(), enabled.end(), [&](const auto& operation) {
                    return operation.operation == selection.operation;
                });
                if (capability == enabled.end()) {
                    continue;
                }
                effectiveResultSize = std::min(maxResultSize, capability->maxResultSize);
            }
            if (!advertisement.Supports(selection, inputSize, effectiveResultSize)) {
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
                const auto& minimumCapabilities = minimum.pluginSlot->m_instance.advertisement.capabilities;
                const auto minimumActive = compute ? minimum.pluginSlot->m_computeActive : minimum.pluginSlot->m_active;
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
                        static_cast<long double>(compute ? minimum.slot->m_computeActive : minimum.slot->m_active) /
                        (compute ? minimum.slot->m_computeCapacity : minimum.slot->m_capacity);
                    if (nodeLoad > minimumNodeLoad) {
                        continue;
                    }
                    if (nodeLoad < minimumNodeLoad) {
                        candidates.clear();
                    }
                }
            }
            candidates.push_back({node, plugin, compute, effectiveResultSize});
        }
    }
    if (candidates.empty()) {
        if (!eligible) {
            return ReserveFailure::kNotFound;
        }
        return hasSessionCapacity ? ReserveFailure::kUnavailable : ReserveFailure::kCapacity;
    }
    auto selected = candidates[bucket.roundRobinCursor++ % candidates.size()];
    ++selected.slot->m_active;
    ++selected.pluginSlot->m_active;
    if (selected.compute) {
        ++selected.slot->m_computeActive;
        ++selected.pluginSlot->m_computeActive;
    }
    return selected;
}

NodeAdmission NodeDirectory::CheckAdmission(
    const PluginSelection& selection, std::size_t inputSize, std::size_t maxResultSize, NodeServiceTimePoint now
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
                advertisement.capabilities.enabledOperations, selection, inputSize, maxResultSize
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
                case PluginCapabilityFailure::kBudgetUnsupported:
                    failure = NodeAdmissionFailure::kBudgetUnsupported;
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

void NodeDirectory::AddWorkerRoutes(const WorkerState& state)
{
    if (!state.hasPluginReport || state.slot == nullptr) {
        return;
    }

    for (const auto& plugin : state.reportedInstances) {
        const auto& descriptor = plugin->m_instance.advertisement.definition;
        auto& workers = m_workersByRelease[{descriptor.release.pluginId, descriptor.release.version}].workers;
        m_versions[descriptor.release.pluginId][descriptor.release.version].insert(descriptor.release.version);
        if (std::find(workers.begin(), workers.end(), state.slot) != workers.end()) {
            continue;
        }
        const auto insertion = std::lower_bound(
            workers.begin(), workers.end(), state.slot,
            [](const std::shared_ptr<NodeSlot>& left, const std::shared_ptr<NodeSlot>& right) {
                return left->m_endpoint < right->m_endpoint;
            }
        );
        workers.insert(insertion, state.slot);
    }
}

void NodeDirectory::RemoveWorkerRoutes(const WorkerState& state)
{
    if (!state.hasPluginReport || state.slot == nullptr) {
        return;
    }

    for (const auto& plugin : state.reportedInstances) {
        const auto& descriptor = plugin->m_instance.advertisement.definition;
        const auto found = m_workersByRelease.find({descriptor.release.pluginId, descriptor.release.version});
        if (found == m_workersByRelease.end()) {
            continue;
        }
        auto& workers = found->second.workers;
        workers.erase(std::remove(workers.begin(), workers.end(), state.slot), workers.end());
        if (workers.empty()) {
            m_workersByRelease.erase(found);
            auto versions = m_versions.find(descriptor.release.pluginId);
            if (versions != m_versions.end()) {
                auto equivalent = versions->second.find(descriptor.release.version);
                if (equivalent != versions->second.end()) {
                    equivalent->second.erase(descriptor.release.version);
                    if (equivalent->second.empty()) {
                        versions->second.erase(equivalent);
                    }
                }
                if (versions->second.empty()) {
                    m_versions.erase(versions);
                }
            }
        }
    }
}

void NodeDirectory::Release(const NodeLease& lease) noexcept
{
    if (lease.compute) {
        --lease.slot->m_computeActive;
        --lease.pluginSlot->m_computeActive;
    }
    if (lease.slot && lease.slot->m_active != 0) {
        --lease.slot->m_active;
    }
    if (lease.pluginSlot && lease.pluginSlot->m_active != 0) {
        --lease.pluginSlot->m_active;
    }
}
}  // namespace dcp
