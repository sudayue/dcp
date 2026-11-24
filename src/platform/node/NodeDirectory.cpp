
#include "NodeDirectory.h"

#include <algorithm>
#include <bitset>
#include <chrono>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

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
};

/** @brief 一个插件代次的逻辑预留；新报告和迟到释放始终持有同一不可复用槽。 */
class NodePluginSlot
{
    friend class NodeDirectory;
    friend class NodeLease;
    PluginInstanceAdvertisement m_instance;
    std::string m_nodeInstanceId;
    std::size_t m_active = 0;
};

NodeLease::NodeLease(
    std::shared_ptr<NodeSlot> slot, std::shared_ptr<NodePluginSlot> pluginSlot, EnabledOperation operation
) noexcept
    : m_slot(std::move(slot))
    , m_pluginSlot(std::move(pluginSlot))
    , m_operation(std::move(operation))
{
}

NodeDispatchTarget NodeLease::Target() const
{
    if (!m_slot || !m_pluginSlot) {
        return {};
    }
    return {
        m_slot->m_endpoint, m_slot->m_instanceId, m_pluginSlot->m_instance.advertisement.contract.release, m_operation,
        m_pluginSlot->m_instance.instanceId
    };
}

NodeDirectory::NodeDirectory(std::chrono::milliseconds heartbeatTimeout)
    : m_heartbeatTimeout(heartbeatTimeout)
{
}
std::shared_ptr<NodeSlot> NodeDirectory::MakeWorkerSlot(
    const std::string& endpoint, const std::string& instanceId, std::uint32_t capacity
)
{
    const auto key = std::make_pair(endpoint, instanceId);
    std::erase_if(m_nodeSlots, [](const auto& entry) { return entry.second.expired(); });
    const auto existing = m_nodeSlots.find(key);
    if (existing != m_nodeSlots.end()) {
        if (auto slot = existing->second.lock()) {
            slot->m_capacity = capacity;
            return slot;
        }
    }
    auto slot = std::make_shared<NodeSlot>();
    slot->m_endpoint = endpoint;
    slot->m_instanceId = instanceId;
    slot->m_capacity = capacity;
    m_nodeSlots[key] = slot;
    return slot;
}

NodeRegistrationChange NodeDirectory::RegisterNode(
    const std::string& endpoint, const std::string& nodeInstanceId, std::uint32_t capacity, NodeServiceTimePoint now
)
{
    if (endpoint.empty() || nodeInstanceId.empty() || capacity == 0) {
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
            state.reportedInstances.clear();
            state.instanceSnapshot.reset();
            ++m_projectionSequence;
        }
        state.lastHeartbeatAt = std::max(state.lastHeartbeatAt, now);
        const bool capacityChanged = state.slot->m_capacity != capacity;
        state.slot->m_capacity = capacity;
        return {
            .result = {.accepted = true, .replacedSession = std::nullopt},
            .directoryChanged = recovering || capacityChanged,
        };
    }

    if (workerIterator != m_workers.end()) {
        replacedSession = NodeSessionIdentity{endpoint, workerIterator->second.instanceId};
    }
    WorkerState state;
    state.instanceId = nodeInstanceId;
    state.lastHeartbeatAt = now;
    state.slot = MakeWorkerSlot(endpoint, nodeInstanceId, capacity);
    decltype(m_workers) prepared;
    prepared.emplace(endpoint, std::move(state));
    NodeRegistrationChange result{
        .result = {.accepted = true, .replacedSession = std::move(replacedSession)},
        .directoryChanged = true,
    };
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
    // 续租只延长存活边界，显式测试时钟倒退也不能使已冻结缓存晚于真实租约。
    worker->second.lastHeartbeatAt = std::max(worker->second.lastHeartbeatAt, now);
    return true;
}

NodePluginReportResult NodeDirectory::ApplyReleaseReport(
    const NodeSessionIdentity& session, std::uint64_t reportSequence, NodePluginSnapshot instances,
    NodeServiceTimePoint now
)
{
    if (!instances) {
        return {false, "插件报告缺少拥有来源"};
    }
    const auto worker = m_workers.find(session.endpoint);
    if (worker == m_workers.end() || worker->second.instanceId != session.instanceId ||
        IsExpired(worker->second, now)) {
        return {false, "节点实例未登记、已经替换或已失租"};
    }
    if (reportSequence == 0 || reportSequence <= worker->second.reportSequence) {
        return {false, "插件报告源序号为零或已经过时"};
    }
    if (instances->size() > kMaxReportedPluginInstances) {
        return {false, "节点插件实例超过4096个"};
    }
    std::erase_if(m_pluginSlots, [](const auto& entry) { return entry.second.expired(); });
    // 实例快照覆盖接纳及校验；临时去重和合同比较只借用其中的值。
    std::map<std::string, std::map<std::string, const PluginContract*, PluginVersionLess>> definitions;
    std::unordered_set<std::string_view> instanceIds;
    std::unordered_set<std::string_view> endpoints;
    std::vector<std::shared_ptr<NodePluginSlot>> prepared;
    instanceIds.reserve(instances->size());
    endpoints.reserve(instances->size());
    prepared.reserve(instances->size());
    for (const auto& instance : *instances) {
        if (const auto error = instance.advertisement.Validate()) {
            return {false, *error};
        }
        if (instance.instanceId.empty() || instance.rpcEndpoint.empty() || instance.instanceName.empty() ||
            !instanceIds.insert(instance.instanceId).second || !endpoints.insert(instance.rpcEndpoint).second) {
            return {false, "节点报告的插件实例身份或端点为空、重复"};
        }
        const auto& definition = instance.advertisement.contract;
        const auto [found, inserted] =
            definitions[definition.release.pluginId].try_emplace(definition.release.version, &definition);
        if (!inserted && !(*found->second == definition)) {
            return {false, "同语义版本的发布文本或业务合同不一致"};
        }
        std::shared_ptr<NodePluginSlot> slot;
        const auto existingSlot = m_pluginSlots.find(instance.instanceId);
        if (existingSlot != m_pluginSlots.end()) {
            const auto previous = existingSlot->second.lock();
            if (previous) {
                const auto& old = previous->m_instance;
                if (old != instance || previous->m_nodeInstanceId != session.instanceId) {
                    return {false, "同一插件实例不能在线更换发布、能力或端点"};
                }
                slot = previous;
            }
        }
        if (!slot) {
            slot = std::make_shared<NodePluginSlot>();
            slot->m_instance = instance;
            slot->m_nodeInstanceId = session.instanceId;
        }
        prepared.push_back(std::move(slot));
    }
    for (const auto& [endpoint, state] : m_workers) {
        if (!state.instanceSnapshot || IsExpired(state, now)) {
            continue;
        }
        for (const auto& slot : state.reportedInstances) {
            const auto& instance = slot->m_instance;
            if (endpoint != session.endpoint && instanceIds.contains(instance.instanceId)) {
                return {false, "同一插件进程不能同时归属两个节点"};
            }
            const auto& definition = instance.advertisement.contract;
            const auto incomingPlugin = definitions.find(definition.release.pluginId);
            if (incomingPlugin == definitions.end()) {
                continue;
            }
            const auto incoming = incomingPlugin->second.find(definition.release.version);
            if (incoming != incomingPlugin->second.end() && !(*incoming->second == definition)) {
                return {false, "在线节点同语义版本的发布文本或业务合同不一致"};
            }
        }
    }
    return CommitReport(worker->second, std::move(prepared), reportSequence, std::move(instances));
}

std::variant<NodeLease, ReserveFailure> NodeDirectory::ReserveNode(
    const PluginSelection& selection, std::size_t inputSize, NodeServiceTimePoint now
)
{
    const auto found = m_workersByRelease.find({selection.release.pluginId, selection.release.version});
    if (found == m_workersByRelease.end()) {
        return ReserveFailure::kNotFound;
    }
    // 候选仅持有稳定槽位，不拥有容量释放权；计数提交后才构造唯一 NodeLease。
    struct Candidate
    {
        std::shared_ptr<NodeSlot> node;
        std::shared_ptr<NodePluginSlot> plugin;
        const EnabledOperation* operation;
    };
    std::vector<Candidate> candidates;
    bool eligible = false;
    auto& bucket = found->second;
    for (const auto& node : bucket.workers) {
        const auto worker = m_workers.find(node->m_endpoint);
        if (worker == m_workers.end() || worker->second.slot != node || IsExpired(worker->second, now)) {
            continue;
        }
        for (const auto& plugin : worker->second.reportedInstances) {
            const auto& advertisement = plugin->m_instance.advertisement;
            const auto matched = advertisement.CheckCapabilities(selection, inputSize);
            const auto* capability = std::get_if<const EnabledOperation*>(&matched);
            if (!capability) {
                continue;
            }
            eligible = true;
            if (node->m_active >= node->m_capacity || plugin->m_active >= advertisement.maxLiveSessions) {
                continue;
            }
            if (!candidates.empty()) {
                const auto& minimum = candidates.front();
                // 目录只预留存活会话；实际计算额度由插件本地独立管理。
                const auto active = plugin->m_active;
                const auto capacity = advertisement.maxLiveSessions;
                const auto& minimumCapabilities = minimum.plugin->m_instance.advertisement;
                const auto minimumActive = minimum.plugin->m_active;
                const auto minimumCapacity = minimumCapabilities.maxLiveSessions;
                const auto load = static_cast<long double>(active) / capacity;
                const auto minimumLoad = static_cast<long double>(minimumActive) / minimumCapacity;
                if (load > minimumLoad) {
                    continue;
                }
                if (load < minimumLoad) {
                    candidates.clear();
                } else {
                    const auto nodeActive = node->m_active;
                    const auto nodeCapacity = node->m_capacity;
                    const auto minimumNodeActive = minimum.node->m_active;
                    const auto minimumNodeCapacity = minimum.node->m_capacity;
                    const auto nodeLoad = static_cast<long double>(nodeActive) / nodeCapacity;
                    const auto minimumNodeLoad = static_cast<long double>(minimumNodeActive) / minimumNodeCapacity;
                    if (nodeLoad > minimumNodeLoad) {
                        continue;
                    }
                    if (nodeLoad < minimumNodeLoad) {
                        candidates.clear();
                    }
                }
            }
            candidates.push_back({node, plugin, *capability});
        }
    }
    if (candidates.empty()) {
        if (!eligible) {
            return ReserveFailure::kNotFound;
        }
        return ReserveFailure::kCapacity;
    }
    auto selected = std::move(candidates[bucket.roundRobinCursor++ % candidates.size()]);
    // 操作复制可分配；先完成复制再提交信用，异常不泄露容量。
    auto operation = *selected.operation;
    ++selected.node->m_active;
    ++selected.plugin->m_active;
    return NodeLease(std::move(selected.node), std::move(selected.plugin), std::move(operation));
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
            auto matched = advertisement.CheckCapabilities(selection, inputSize);
            if (const auto* operation = std::get_if<const EnabledOperation*>(&matched)) {
                return (*operation)->operation;
            }
            switch (std::get<PluginCapabilityFailure>(matched)) {
                case PluginCapabilityFailure::kContractNotFound:
                    break;
                case PluginCapabilityFailure::kOperationDisabled:
                    if (failure == NodeAdmissionFailure::kContractNotFound) {
                        failure = NodeAdmissionFailure::kOperationDisabled;
                    }
                    break;
                case PluginCapabilityFailure::kInputTooLarge:
                    failure = NodeAdmissionFailure::kCapacityUnsupported;
                    break;
            }
        }
    }
    return failure;
}

std::shared_ptr<const PluginReleaseSnapshot> NodeDirectory::FreezeReleases(NodeServiceTimePoint now) const
{
    if (m_releaseSnapshot && m_releaseSnapshotSequence == m_projectionSequence && now >= m_releaseSampledAt &&
        now <= m_releaseValidThrough) {
        return m_releaseSnapshot;
    }
    // 心跳只会延长租约：继续用旧边界最多提前重算，不会把失租广告放行。
    auto validThrough = NodeServiceTimePoint::max();
    constexpr auto kMaxComparableTimeout =
        std::chrono::duration_cast<std::chrono::milliseconds>(NodeServiceTimePoint::duration::max());
    if (m_heartbeatTimeout >= std::chrono::milliseconds::zero() && m_heartbeatTimeout <= kMaxComparableTimeout) {
        const auto timeout = std::chrono::duration_cast<NodeServiceTimePoint::duration>(m_heartbeatTimeout);
        for (const auto& [endpoint, state] : m_workers) {
            static_cast<void>(endpoint);
            if (state.instanceSnapshot && !IsExpired(state, now)) {
                const auto maximumStart = NodeServiceTimePoint::max() - timeout;
                const auto expiry = state.lastHeartbeatAt <= maximumStart ? state.lastHeartbeatAt + timeout
                                                                          : NodeServiceTimePoint::max();
                validThrough = std::min(validThrough, expiry);
            }
        }
    }
    std::vector<const PluginRelease*> releases;
    releases.reserve(m_versions.size());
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
                        const auto& release = slot->m_instance.advertisement.contract.release;
                        if (release.pluginId == pluginId && release.version == spelling) {
                            releases.push_back(&release);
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
    const bool unchanged = m_releaseSnapshot && m_releaseSnapshot->size() == releases.size() &&
                           std::equal(
                               m_releaseSnapshot->begin(), m_releaseSnapshot->end(), releases.begin(),
                               [](const auto& frozen, const auto* release) { return frozen.second == *release; }
                           );
    if (!unchanged) {
        PluginReleaseSnapshot snapshot;
        for (const auto* release : releases) {
            snapshot.emplace(release->pluginId, *release);
        }
        m_releaseSnapshot = std::make_shared<const PluginReleaseSnapshot>(std::move(snapshot));
    }
    m_releaseSnapshotSequence = m_projectionSequence;
    m_releaseSampledAt = now;
    m_releaseValidThrough = validThrough;
    return m_releaseSnapshot;
}

std::variant<RootSelection, RootSelectionFailure> NodeDirectory::PrepareRoot(
    const RootSelectionInput& input, NodeServiceTimePoint now
) const
{
    const auto& [pluginId, inputEncoding, inputSize, maxResultSize, requestedOutputEncoding] = input;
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
            if (advertisement.contract.release != release->second) {
                continue;
            }
            if (!selected) {
                selected = FindPluginOperation(advertisement.contract.operations, "calculate");
                if (!selected && advertisement.contract.operations.size() == 1) {
                    selected = &advertisement.contract.operations.front();
                }
                if (!selected) {
                    return RootSelectionFailure::kNoDefaultOperation;
                }
            }
            const auto* capability = advertisement.FindOperation(selected->name);
            if (capability && inputSize <= capability->maxInputBytes) {
                budget = std::max(budget, std::min(maxResultSize, capability->maxResultBytes));
            }
        }
    }
    if (budget == 0) {
        return RootSelectionFailure::kCapacityUnsupported;
    }
    if (selected->inputEncoding != inputEncoding) {
        return RootSelectionFailure::kEncodingMismatch;
    }
    const auto output = ResolveOutputEncoding(*selected, requestedOutputEncoding);
    if (!output) {
        return RootSelectionFailure::kOutputNotAcceptable;
    }
    return RootSelection{std::move(releases), {release->second, selected->name}, *selected, budget, *output};
}

PluginDiscoveryResult NodeDirectory::ListPluginPublications(
    NodeServiceTimePoint now, std::size_t maxProfiles, std::string_view pluginId
) const
{
    using ProfileKey =
        std::tuple<std::string, std::string, std::size_t, std::size_t, std::size_t, std::size_t, std::size_t>;
    struct Profile
    {
        const PluginContract* contract = nullptr;
        AvailablePluginPublication publication;
        std::bitset<kMaxPluginOperationCount> enabled;
    };
    std::map<ProfileKey, Profile> profiles;
    for (const auto& [endpoint, state] : m_workers) {
        (void)endpoint;
        if (!state.instanceSnapshot || IsExpired(state, now)) {
            continue;
        }
        for (const auto& plugin : state.reportedInstances) {
            const auto& advertisement = plugin->m_instance.advertisement;
            const auto& contract = advertisement.contract;
            if (!pluginId.empty() && contract.release.pluginId != pluginId) {
                continue;
            }
            const auto& limits = advertisement.publishedLimits;
            ProfileKey key{contract.release.pluginId, contract.release.version,   limits.maxActiveExecutions,
                           limits.maxQueuedTasks,     limits.maxQueuedInputBytes, limits.maxInputBytes,
                           limits.maxResultBytes};
            // 在分配新档位和复制操作前拒绝，已有档位的启用集合合并不额外占额度。
            if (profiles.size() == maxProfiles && !profiles.contains(key)) {
                return PluginDiscoveryFailure::kCapacity;
            }
            auto [found, inserted] = profiles.try_emplace(std::move(key));
            auto& profile = found->second;
            if (inserted) {
                profile.contract = &contract;
                profile.publication.release = contract.release;
                profile.publication.displayName = advertisement.displayName;
                profile.publication.publishedLimits = limits;
            } else if (advertisement.displayName < profile.publication.displayName) {
                profile.publication.displayName = advertisement.displayName;
            }
            // 接纳已保证同发布完整合同相等且启用项属于合同，下标可在同一档位内合并。
            for (const auto& enabled : advertisement.enabledOperations) {
                const auto* operation = FindPluginOperation(contract.operations, enabled.operation.name);
                const auto index = static_cast<std::size_t>(operation - contract.operations.data());
                profile.enabled[index] = true;
            }
        }
    }
    std::vector<AvailablePluginPublication> result;
    result.reserve(profiles.size());
    for (auto& [key, profile] : profiles) {
        (void)key;
        auto& publication = profile.publication;
        publication.operations.reserve(profile.enabled.count());
        // 所有实例的启用集合已合并，此时只沿完整合同输出一次，实例排列不影响发现顺序。
        for (std::size_t index = 0; index < profile.contract->operations.size(); ++index) {
            if (profile.enabled[index]) {
                publication.operations.push_back(profile.contract->operations[index]);
            }
        }
        result.push_back(std::move(publication));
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
        NodeSnapshot snapshot;
        snapshot.session = {endpoint, state.instanceId};
        snapshot.sequence = m_projectionSequence;
        snapshot.instanceSnapshot = state.instanceSnapshot;
        snapshot.online = static_cast<bool>(snapshot.instanceSnapshot);
        result.push_back(std::move(snapshot));
    }
    return result;
}

std::size_t NodeDirectory::NodeCount() const
{
    return m_workers.size();
}

bool NodeDirectory::HasNode(const std::string& endpoint) const
{
    return m_workers.contains(endpoint);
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
    WorkerState& state, std::vector<std::shared_ptr<NodePluginSlot>> instances, std::uint64_t reportSequence,
    NodePluginSnapshot snapshot
)
{
    // 仅准备此节点旧/新报告涉及的发布桶和插件版本索引，不复制完整目录。
    decltype(m_workersByRelease) preparedRoutes;
    const auto prepareRoute = [&](const PluginRelease& release) -> WorkerRouteBucket& {
        const auto [prepared, inserted] = preparedRoutes.try_emplace(std::make_pair(release.pluginId, release.version));
        if (inserted) {
            const auto current = m_workersByRelease.find(prepared->first);
            if (current != m_workersByRelease.end()) {
                prepared->second = current->second;
            }
        }
        return prepared->second;
    };
    for (const auto& plugin : state.reportedInstances) {
        auto& workers = prepareRoute(plugin->m_instance.advertisement.contract.release).workers;
        std::erase(workers, state.slot);
    }
    for (const auto& plugin : instances) {
        auto& workers = prepareRoute(plugin->m_instance.advertisement.contract.release).workers;
        const auto insertion = std::ranges::lower_bound(workers, state.slot->m_endpoint, {}, &NodeSlot::m_endpoint);
        if (insertion == workers.end() || *insertion != state.slot) {
            workers.insert(insertion, state.slot);
        }
    }
    decltype(m_versions) preparedVersions;
    for (const auto& [release, bucket] : preparedRoutes) {
        const auto [prepared, inserted] = preparedVersions.try_emplace(release.first);
        if (inserted) {
            const auto current = m_versions.find(release.first);
            if (current != m_versions.end()) {
                prepared->second = current->second;
            }
        }
        auto& versions = prepared->second;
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
    preparedSlots.reserve(instances.size());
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
    state.instanceSnapshot = std::move(snapshot);
    state.reportSequence = reportSequence;
    ++m_projectionSequence;
    return result;
}

void NodeDirectory::RemoveWorkerRoutes(const WorkerState& state)
{
    // 只查此节点报告涉及的桶，借用槽位中的发布键，撤销提交无需分配。
    for (const auto& plugin : state.reportedInstances) {
        const auto& published = plugin->m_instance.advertisement.contract.release;
        const auto route = m_workersByRelease.find(RouteKeyView{published.pluginId, published.version});
        if (route == m_workersByRelease.end()) {
            continue;
        }
        auto& workers = route->second.workers;
        const auto worker = std::ranges::lower_bound(workers, state.slot->m_endpoint, {}, &NodeSlot::m_endpoint);
        if (worker == workers.end() || *worker != state.slot) {
            continue;
        }
        workers.erase(worker);
        if (!workers.empty()) {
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
        m_workersByRelease.erase(route);
    }
}

void NodeDirectory::Release(NodeLease&& lease) noexcept
{
    if (!lease.m_slot || !lease.m_pluginSlot) {
        return;
    }
    --lease.m_slot->m_active;
    --lease.m_pluginSlot->m_active;
    lease.m_slot.reset();
    lease.m_pluginSlot.reset();
}

}  // namespace dcp
