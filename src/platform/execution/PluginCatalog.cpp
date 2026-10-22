/**
 * @file PluginCatalog.cpp
 * @brief 执行节点插件实例、冻结身份、实时路由与容量信用的值规则。
 */

#include "PluginCatalog.h"

#include <algorithm>
#include <limits>
#include <stdexcept>
#include <utility>

#include "contracts/PluginMemory.h"
#include "contracts/PluginVersion.h"

namespace dcp {
namespace {
node_execution::RuntimeToken InstanceToken(const node_execution::PluginInstance& instance)
{
    return {instance.rpcEndpoint, instance.instanceId};
}

// 已由实例 UUID 索引定位；登记一致性只比较冻结信息，不包含心跳或在途数量。
bool MatchesRegistration(const node_execution::PluginInstance& instance, const PluginInstanceAdvertisement& command)
{
    return instance.rpcEndpoint == command.rpcEndpoint && instance.instanceName == command.instanceName &&
           instance.advertisement == command.advertisement && instance.processId == command.processId &&
           instance.processStartTicks == command.processStartTicks;
}
}  // namespace

bool RegisterResult::IsSuccess() const
{
    return status == RegisterStatus::kRegistered || status == RegisterStatus::kIdempotent;
}

bool RegisterResult::IsChanged() const
{
    return status == RegisterStatus::kRegistered;
}

PluginCatalog::PluginCatalog(PluginCatalogOptions options)
    : m_options(std::move(options))
{
    if (m_options.maxInputSize == 0) {
        throw std::invalid_argument("插件目录输入上限必须为正");
    }
}

RegisterResult PluginCatalog::RegisterPlugin(PluginInstanceAdvertisement command, node_execution::TimePoint now)
{
    if (const auto error = command.advertisement.Validate()) {
        return {RegisterStatus::kInvalid, *error, {}};
    }
    if (command.instanceId.empty() || command.rpcEndpoint.empty() || command.instanceName.empty()) {
        return {RegisterStatus::kInvalid, "实例标识、端点或展示名称为空", {}};
    }
    if (m_replacedInstanceIds.count(command.instanceId) != 0) {
        return {RegisterStatus::kConflict, "该插件进程已被新实例替换，不能重新登记", {}};
    }
    // 完整原声明先校验，随后仅收紧实际输入能力，不能用钳制掩盖越界声明。
    for (auto& capability : command.advertisement.enabledOperations) {
        capability.maxInputBytes = std::min(capability.maxInputBytes, m_options.maxInputSize);
    }
    const auto existing = m_instances.find(command.instanceId);
    if (existing != m_instances.end()) {
        auto& record = existing->second;
        if (!MatchesRegistration(record.instance, command)) {
            return {
                RegisterStatus::kConflict, "同一实例不能更换发布描述、容量、端点或进程身份",
                InstanceToken(record.instance)
            };
        }
        if (record.registered && record.instance.heartbeatDeadline > now) {
            record.instance.heartbeatDeadline = now + m_options.heartbeatTimeout;
            return {RegisterStatus::kIdempotent, "幂等重复注册", InstanceToken(record.instance)};
        }
    }
    std::optional<std::string> replacedInstanceId;
    for (const auto& [instanceId, record] : m_instances) {
        const auto& instance = record.instance;
        const bool live = record.registered && instance.heartbeatDeadline > now;
        const auto& descriptor = instance.advertisement.contract;
        if (live && descriptor.release.pluginId == command.advertisement.contract.release.pluginId &&
            ComparePluginVersions(descriptor.release.version, command.advertisement.contract.release.version) == 0 &&
            !(descriptor == command.advertisement.contract)) {
            return {RegisterStatus::kConflict, "同语义版本的发布文本或业务合同不一致", {}};
        }
        if (instanceId != command.instanceId && instance.rpcEndpoint == command.rpcEndpoint) {
            if (live && descriptor.release.pluginId != command.advertisement.contract.release.pluginId) {
                return {RegisterStatus::kConflict, "端点已由其他插件占用", {}};
            }
            replacedInstanceId = instanceId;
        }
    }
    if (replacedInstanceId && m_replacedInstanceIds.size() >= kMaxReplacedIdentities) {
        return {RegisterStatus::kConflict, "插件替换身份隔离容量已满，不能丢弃旧 UUID 防护", {}};
    }
    if (existing == m_instances.end() && !replacedInstanceId && m_instances.size() >= kMaxEndpointIdentities) {
        return {RegisterStatus::kConflict, "插件端点身份容量已满", {}};
    }
    node_execution::PluginInstance instance;
    instance.advertisement = std::move(command.advertisement);
    instance.instanceId = std::move(command.instanceId);
    instance.instanceName = std::move(command.instanceName);
    instance.processId = command.processId;
    instance.processStartTicks = command.processStartTicks;
    instance.rpcEndpoint = std::move(command.rpcEndpoint);
    instance.heartbeatDeadline = now + m_options.heartbeatTimeout;
    if (existing != m_instances.end()) {
        instance.activeInvocations = existing->second.instance.activeInvocations;
    }
    // 恢复可见性必须通知完整报告；仍活跃的重复登记已在上方幂等返回。
    return CommitRegistration(std::move(instance), std::move(replacedInstanceId));
}

RegisterResult PluginCatalog::CommitRegistration(
    node_execution::PluginInstance instance, std::optional<std::string> replacedInstanceId
)
{
    const InstanceRecord* previous = nullptr;
    if (replacedInstanceId) {
        previous = &m_instances.at(*replacedInstanceId);
    }
    // 只准备本次涉及的至多两个发布桶；容器节点和返回值均在修改权威目录之前建立。
    decltype(m_pluginsByRelease) preparedRoutes;
    const auto prepareRoute = [&](const node_execution::PluginInstance& target) -> PluginRouteBucket& {
        const auto key = std::make_pair(
            target.advertisement.contract.release.pluginId, target.advertisement.contract.release.version
        );
        const auto prepared = preparedRoutes.find(key);
        if (prepared != preparedRoutes.end()) {
            return prepared->second;
        }
        const auto current = m_pluginsByRelease.find(key);
        return preparedRoutes.emplace(key, current == m_pluginsByRelease.end() ? PluginRouteBucket{} : current->second)
            .first->second;
    };
    if (previous) {
        auto& ids = prepareRoute(previous->instance).instanceIds;
        const auto member = std::lower_bound(ids.begin(), ids.end(), previous->instance.instanceId);
        if (member != ids.end() && *member == previous->instance.instanceId) {
            ids.erase(member);
        }
    }
    auto& ids = prepareRoute(instance).instanceIds;
    const auto own = std::lower_bound(ids.begin(), ids.end(), instance.instanceId);
    if (own != ids.end() && *own == instance.instanceId) {
        ids.erase(own);
    }
    ids.insert(std::lower_bound(ids.begin(), ids.end(), instance.instanceId), instance.instanceId);
    decltype(m_instances) preparedInstances;
    auto token = InstanceToken(instance);
    preparedInstances.emplace(token.instanceId, InstanceRecord{std::move(instance)});
    decltype(m_retiredInstances) preparedRetired;
    if (previous && previous->instance.activeInvocations != 0) {
        preparedRetired.emplace(
            previous->instance.instanceId,
            RetiredInvocations{previous->instance.rpcEndpoint, previous->instance.activeInvocations}
        );
    }
    decltype(m_replacedInstanceIds) preparedReplaced;
    if (replacedInstanceId) {
        preparedReplaced.insert(*replacedInstanceId);
    }
    // 冻结身份接管始终隔离旧 UUID；只有尚未撤销的登记产生一次移除事件。
    std::optional<node_execution::PluginRemoved> replaced;
    if (previous && previous->registered) {
        replaced = node_execution::PluginRemoved{
            InstanceToken(previous->instance), node_execution::PluginRemovalReason::kRuntimeReplaced
        };
    }
    RegisterResult result{RegisterStatus::kRegistered, "注册成功", std::move(token), std::move(replaced)};
    m_instances.reserve(m_instances.size() + 1);
    m_retiredInstances.reserve(m_retiredInstances.size() + preparedRetired.size());
    m_replacedInstanceIds.reserve(m_replacedInstanceIds.size() + preparedReplaced.size());

    // 默认字符串散列及比较不抛异常；容量已准备，节点转移和 vector::swap 不再分配。
    m_instances.erase(result.instance.instanceId);
    if (replacedInstanceId) {
        m_instances.erase(*replacedInstanceId);
        m_replacedInstanceIds.insert(preparedReplaced.extract(preparedReplaced.begin()));
    }
    m_instances.insert(preparedInstances.extract(result.instance.instanceId));
    if (!preparedRetired.empty()) {
        m_retiredInstances.insert(preparedRetired.extract(preparedRetired.begin()));
    }
    while (!preparedRoutes.empty()) {
        auto prepared = preparedRoutes.begin();
        const auto current = m_pluginsByRelease.find(prepared->first);
        if (prepared->second.instanceIds.empty()) {
            m_pluginsByRelease.erase(prepared->first);
            preparedRoutes.erase(prepared);
        } else if (current != m_pluginsByRelease.end()) {
            current->second.instanceIds.swap(prepared->second.instanceIds);
            preparedRoutes.erase(prepared);
        } else {
            m_pluginsByRelease.insert(preparedRoutes.extract(prepared));
        }
    }
    return result;
}

bool PluginCatalog::Touch(const node_execution::RuntimeToken& expected, node_execution::TimePoint now)
{
    const auto instanceIterator = m_instances.find(expected.instanceId);
    if (instanceIterator == m_instances.end() || !instanceIterator->second.registered ||
        !MatchesToken(instanceIterator->second.instance, expected) ||
        instanceIterator->second.instance.heartbeatDeadline <= now) {
        return false;
    }
    instanceIterator->second.instance.heartbeatDeadline = now + m_options.heartbeatTimeout;
    return true;
}

std::optional<node_execution::PluginRemoved> PluginCatalog::Remove(
    const node_execution::RuntimeToken& expected, node_execution::PluginRemovalReason reason
)
{
    const auto instanceIterator = m_instances.find(expected.instanceId);
    if (instanceIterator == m_instances.end() || !instanceIterator->second.registered ||
        !MatchesToken(instanceIterator->second.instance, expected)) {
        return std::nullopt;
    }
    node_execution::PluginRemoved removed;
    removed.instance = InstanceToken(instanceIterator->second.instance);
    removed.reason = reason;
    RemoveInstance(instanceIterator->first);
    return removed;
}

std::optional<node_execution::PluginTarget> PluginCatalog::Reserve(
    const PluginSelection& selection, std::size_t inputSize, node_execution::TimePoint now,
    std::string_view expectedInstanceId
)
{
    const auto found = m_pluginsByRelease.find({selection.release.pluginId, selection.release.version});
    if (found == m_pluginsByRelease.end()) {
        return std::nullopt;
    }
    auto& bucket = found->second;
    const auto count = bucket.instanceIds.size();
    if (count == 0) {
        return std::nullopt;
    }
    node_execution::PluginInstance* selected = nullptr;
    const EnabledOperation* selectedOperation = nullptr;
    long double lowestLoad = std::numeric_limits<long double>::max();
    const auto start = bucket.roundRobinCursor++ % count;
    for (std::size_t offset = 0; offset < count; ++offset) {
        auto& record = m_instances.at(bucket.instanceIds[(start + offset) % count]);
        auto& instance = record.instance;
        const auto matched = instance.advertisement.CheckCapabilities(selection, inputSize);
        const auto* operation = std::get_if<const EnabledOperation*>(&matched);
        if (!record.registered || (!expectedInstanceId.empty() && instance.instanceId != expectedInstanceId) ||
            instance.heartbeatDeadline <= now || !operation ||
            instance.activeInvocations >= instance.advertisement.maxLiveSessions) {
            continue;
        }
        const auto load = static_cast<long double>(instance.activeInvocations) / instance.advertisement.maxLiveSessions;
        if (load < lowestLoad) {
            lowestLoad = load;
            selected = &instance;
            selectedOperation = *operation;
        }
    }
    if (!selected) {
        return std::nullopt;
    }
    node_execution::PluginTarget target{
        selected->instanceId, selected->rpcEndpoint, selected->advertisement.contract.release, *selectedOperation
    };
    ++selected->activeInvocations;
    return target;
}
void PluginCatalog::Release(const node_execution::PluginTarget& target) noexcept
{
    const auto found = m_instances.find(target.instanceId);
    if (found != m_instances.end() && found->second.instance.rpcEndpoint == target.rpcEndpoint &&
        found->second.instance.activeInvocations > 0) {
        --found->second.instance.activeInvocations;
        return;
    }
    const auto retired = m_retiredInstances.find(target.instanceId);
    if (retired != m_retiredInstances.end() && retired->second.rpcEndpoint == target.rpcEndpoint &&
        retired->second.active > 0) {
        --retired->second.active;
        if (retired->second.active == 0) {
            m_retiredInstances.erase(retired);
        }
    }
}

bool PluginCatalog::Contains(const node_execution::RuntimeToken& token, node_execution::TimePoint now) const
{
    const auto found = m_instances.find(token.instanceId);
    return found != m_instances.end() && found->second.registered && found->second.instance.heartbeatDeadline > now &&
           MatchesToken(found->second.instance, token);
}

std::optional<node_execution::PluginInstance> PluginCatalog::Find(
    std::string_view instanceId, node_execution::TimePoint now
) const
{
    const auto instanceIterator = m_instances.find(std::string(instanceId));
    if (instanceIterator == m_instances.end() || !instanceIterator->second.registered ||
        instanceIterator->second.instance.heartbeatDeadline <= now) {
        return std::nullopt;
    }
    return instanceIterator->second.instance;
}

node_execution::PluginProjection PluginCatalog::Capture(node_execution::TimePoint now) const
{
    node_execution::PluginProjection projection;
    projection.plugins.reserve(m_instances.size());
    for (const auto& [instanceId, record] : m_instances) {
        (void)instanceId;
        if (record.registered && record.instance.heartbeatDeadline > now) {
            projection.plugins.push_back(record.instance);
        }
    }
    // 字典序排序保证投影稳定：实例增删会导致 unordered_map 遍历序变化，进而引发上报指纹抖动
    std::sort(
        projection.plugins.begin(), projection.plugins.end(),
        [](const node_execution::PluginInstance& left, const node_execution::PluginInstance& right) {
            return left.instanceId < right.instanceId;
        }
    );
    return projection;
}

std::optional<std::size_t> PluginCatalog::ActivityLimit(
    const node_execution::RuntimeToken& token, node_execution::TimePoint now
) const
{
    const auto found = m_instances.find(token.instanceId);
    if (found == m_instances.end() || !found->second.registered || found->second.instance.heartbeatDeadline <= now ||
        !MatchesToken(found->second.instance, token)) {
        return std::nullopt;
    }
    return found->second.instance.advertisement.maxActiveExecutions;
}

std::size_t PluginCatalog::AdvertisementSnapshotBytes(node_execution::TimePoint now) const
{
    std::size_t bytes = sizeof(std::vector<PluginInstanceAdvertisement>);
    for (const auto& [id, record] : m_instances) {
        static_cast<void>(id);
        const auto& instance = record.instance;
        if (!record.registered || instance.heartbeatDeadline <= now) {
            continue;
        }
        const auto instanceBytes = PluginInstanceMemoryBytes(
            instance.advertisement, instance.instanceId, instance.rpcEndpoint, instance.instanceName
        );
        if (instanceBytes > std::numeric_limits<std::size_t>::max() - bytes) {
            return std::numeric_limits<std::size_t>::max();
        }
        bytes += instanceBytes;
    }
    return bytes;
}

std::vector<PluginInstanceAdvertisement> PluginCatalog::CaptureAdvertisements(node_execution::TimePoint now) const
{
    std::vector<PluginInstanceAdvertisement> result;
    result.reserve(Count(now));
    for (const auto& [instanceId, record] : m_instances) {
        if (record.registered && record.instance.heartbeatDeadline > now) {
            const auto& instance = record.instance;
            result.push_back(
                {instanceId, instance.rpcEndpoint, instance.instanceName, instance.advertisement, instance.processId,
                 instance.processStartTicks}
            );
        }
    }
    std::sort(result.begin(), result.end(), [](const auto& left, const auto& right) {
        return left.instanceId < right.instanceId;
    });
    return result;
}

std::vector<node_execution::PluginRemoved> PluginCatalog::Clear(node_execution::PluginRemovalReason reason)
{
    std::vector<node_execution::PluginRemoved> removed;
    removed.reserve(m_instances.size());
    for (const auto& entry : m_instances) {
        if (entry.second.registered) {
            removed.push_back({InstanceToken(entry.second.instance), reason});
        }
    }
    for (auto& entry : m_instances) {
        entry.second.registered = false;
    }
    m_pluginsByRelease.clear();
    return removed;
}

std::size_t PluginCatalog::Count(node_execution::TimePoint now) const
{
    return static_cast<std::size_t>(std::count_if(m_instances.begin(), m_instances.end(), [&now](const auto& entry) {
        return entry.second.registered && entry.second.instance.heartbeatDeadline > now;
    }));
}

std::vector<node_execution::PluginRemoved> PluginCatalog::Expire(node_execution::TimePoint now)
{
    std::vector<std::string> expiredInstanceIds;
    for (const auto& [instanceId, record] : m_instances) {
        if (record.registered && record.instance.heartbeatDeadline <= now) {
            expiredInstanceIds.push_back(instanceId);
        }
    }
    // 字典序排序保证移除通知顺序确定，便于测试断言与日志比对
    std::sort(expiredInstanceIds.begin(), expiredInstanceIds.end());

    std::vector<node_execution::PluginRemoved> removed;
    removed.reserve(expiredInstanceIds.size());
    for (const auto& instanceId : expiredInstanceIds) {
        removed.push_back(
            {InstanceToken(m_instances.at(instanceId).instance), node_execution::PluginRemovalReason::kHeartbeatTimeout}
        );
        RemoveInstance(instanceId);
    }
    return removed;
}

void PluginCatalog::RemoveInstance(const std::string& instanceId)
{
    const auto instance = m_instances.find(instanceId);
    if (instance == m_instances.end()) {
        return;
    }
    RemoveRouteMember(instance->second.instance);
    instance->second.registered = false;
}

void PluginCatalog::RemoveRouteMember(const node_execution::PluginInstance& instance)
{
    const auto found = m_pluginsByRelease.find(
        {instance.advertisement.contract.release.pluginId, instance.advertisement.contract.release.version}
    );
    if (found == m_pluginsByRelease.end()) {
        return;
    }
    auto& ids = found->second.instanceIds;
    const auto member = std::lower_bound(ids.begin(), ids.end(), instance.instanceId);
    if (member != ids.end() && *member == instance.instanceId) {
        ids.erase(member);
    }
    if (ids.empty()) {
        m_pluginsByRelease.erase(found);
    }
}

bool PluginCatalog::MatchesToken(
    const node_execution::PluginInstance& instance, const node_execution::RuntimeToken& token
) const
{
    return instance.instanceId == token.instanceId && instance.rpcEndpoint == token.rpcEndpoint;
}

}  // namespace dcp
