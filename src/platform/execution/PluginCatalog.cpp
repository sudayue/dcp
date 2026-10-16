/**
 * @file PluginCatalog.cpp
 * @brief Worker Plugin 唯一状态权威实现（C09.1-04 identity-only）
 */

#include "PluginCatalog.h"

#include <algorithm>
#include <limits>
#include <stdexcept>
#include <utility>

namespace dcp {
namespace {
// 已由实例 UUID 索引定位；登记一致性只比较冻结信息，不包含心跳或在途数量。
bool MatchesRegistration(const node_execution::PluginInstance& instance, const PluginInstanceAdvertisement& command)
{
    return instance.rpcEndpoint == command.rpcEndpoint && instance.instanceName == command.instanceName &&
           instance.descriptor == command.advertisement.definition &&
           instance.policy == command.advertisement.capabilities;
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
    // 完整原声明先校验，随后仅收紧实际输入能力，不能用钳制掩盖越界声明。
    for (auto& capability : command.advertisement.capabilities.enabledOperations) {
        capability.maxInputSize = std::min(capability.maxInputSize, m_options.maxInputSize);
    }
    const auto existing = m_instances.find(command.instanceId);
    if (existing != m_instances.end()) {
        if (!MatchesRegistration(existing->second, command)) {
            return {RegisterStatus::kConflict, "同一实例不能更换发布描述、容量或端点", existing->second};
        }
        if (existing->second.heartbeatDeadline > now) {
            existing->second.heartbeatDeadline = now + m_options.heartbeatTimeout;
            return {RegisterStatus::kIdempotent, "幂等重复注册", existing->second};
        }
    }
    std::optional<node_execution::PluginRemoved> replaced;
    for (const auto& [instanceId, instance] : m_instances) {
        (void)instanceId;
        if (instance.heartbeatDeadline <= now) {
            continue;
        }
        const auto& descriptor = instance.descriptor;
        if (descriptor.release.pluginId == command.advertisement.definition.release.pluginId &&
            ComparePluginVersions(descriptor.release.version, command.advertisement.definition.release.version) == 0 &&
            (descriptor.release.version != command.advertisement.definition.release.version ||
             descriptor.release.packageDigest != command.advertisement.definition.release.packageDigest ||
             descriptor.operations != command.advertisement.definition.operations)) {
            return {RegisterStatus::kConflict, "同语义版本的发布文本、内容摘要或业务合同不一致", {}};
        }
        if (instance.rpcEndpoint == command.rpcEndpoint) {
            // 过期实例恢复前必须复核当前端点归属，旧 UUID 不能续租后与新实例同时在线。
            if (existing != m_instances.end()) {
                return {RegisterStatus::kConflict, "过期实例端点已由新实例占用", {}};
            }
            if (descriptor.release.pluginId != command.advertisement.definition.release.pluginId) {
                return {RegisterStatus::kConflict, "端点已由其他插件占用", {}};
            }
            replaced = node_execution::PluginRemoved{instance, node_execution::PluginRemovalReason::kRuntimeReplaced};
        }
    }
    if (existing != m_instances.end()) {
        existing->second.heartbeatDeadline = now + m_options.heartbeatTimeout;
        return {RegisterStatus::kIdempotent, "幂等重复注册", existing->second};
    }
    const auto retired = m_retiredInstances.find(command.instanceId);
    if (retired != m_retiredInstances.end() && !MatchesRegistration(retired->second, command)) {
        return {RegisterStatus::kConflict, "未排空的同一进程不能更换冻结实例能力", retired->second};
    }
    node_execution::PluginInstance instance;
    instance.descriptor = std::move(command.advertisement.definition);
    instance.policy = std::move(command.advertisement.capabilities);
    instance.instanceId = std::move(command.instanceId);
    instance.instanceName = std::move(command.instanceName);
    instance.rpcEndpoint = std::move(command.rpcEndpoint);
    instance.heartbeatDeadline = now + m_options.heartbeatTimeout;
    if (retired != m_retiredInstances.end()) {
        instance.activeInvocations = retired->second.activeInvocations;
    }
    return CommitRegistration(std::move(instance), std::move(replaced));
}

RegisterResult PluginCatalog::CommitRegistration(
    node_execution::PluginInstance instance, std::optional<node_execution::PluginRemoved> replaced
)
{
    // 只准备本次涉及的至多两个发布桶；容器节点和返回值均在修改权威目录之前建立。
    decltype(m_pluginsByRelease) preparedRoutes;
    const auto prepareRoute = [&](const node_execution::PluginInstance& target) -> PluginRouteBucket& {
        const auto key = std::make_pair(target.descriptor.release.pluginId, target.descriptor.release.version);
        const auto current = m_pluginsByRelease.find(key);
        return preparedRoutes.emplace(key, current == m_pluginsByRelease.end() ? PluginRouteBucket{} : current->second)
            .first->second;
    };
    if (replaced) {
        auto& ids = prepareRoute(replaced->instance).instanceIds;
        const auto member = std::lower_bound(ids.begin(), ids.end(), replaced->instance.instanceId);
        if (member != ids.end() && *member == replaced->instance.instanceId) {
            ids.erase(member);
        }
    }
    auto& ids = prepareRoute(instance).instanceIds;
    ids.insert(std::lower_bound(ids.begin(), ids.end(), instance.instanceId), instance.instanceId);
    decltype(m_instances) preparedInstances;
    preparedInstances.emplace(instance.instanceId, instance);
    decltype(m_retiredInstances) preparedRetired;
    if (replaced && replaced->instance.activeInvocations != 0) {
        preparedRetired.emplace(replaced->instance.instanceId, replaced->instance);
    }
    RegisterResult result{RegisterStatus::kRegistered, "注册成功", std::move(instance), std::move(replaced)};
    m_instances.reserve(m_instances.size() + 1);
    m_retiredInstances.reserve(m_retiredInstances.size() + preparedRetired.size());

    // 默认字符串散列及比较不抛异常；容量已准备，节点转移和 vector::swap 不再分配。
    m_retiredInstances.erase(result.instance.instanceId);
    if (result.replaced) {
        m_instances.erase(result.replaced->instance.instanceId);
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
    if (instanceIterator == m_instances.end() || !MatchesToken(instanceIterator->second, expected) ||
        instanceIterator->second.heartbeatDeadline <= now) {
        return false;
    }
    instanceIterator->second.heartbeatDeadline = now + m_options.heartbeatTimeout;
    return true;
}

std::optional<node_execution::PluginRemoved> PluginCatalog::Remove(
    const node_execution::RuntimeToken& expected, node_execution::PluginRemovalReason reason
)
{
    const auto instanceIterator = m_instances.find(expected.instanceId);
    if (instanceIterator == m_instances.end() || !MatchesToken(instanceIterator->second, expected)) {
        return std::nullopt;
    }
    node_execution::PluginRemoved removed;
    removed.instance = instanceIterator->second;
    removed.reason = reason;
    RemoveInstance(instanceIterator->first);
    return removed;
}

std::optional<node_execution::PluginTarget> PluginCatalog::Reserve(
    const PluginSelection& selection, std::size_t inputSize, std::size_t maxResultSize, node_execution::TimePoint now,
    std::string_view expectedInstanceId
)
{
    const auto found = m_pluginsByRelease.find({selection.release.pluginId, selection.release.version});
    if (found == m_pluginsByRelease.end() || maxResultSize == 0) {
        return std::nullopt;
    }
    auto& bucket = found->second;
    const auto count = bucket.instanceIds.size();
    if (count == 0) {
        return std::nullopt;
    }
    node_execution::PluginInstance* selected = nullptr;
    long double lowestLoad = std::numeric_limits<long double>::max();
    const auto start = bucket.roundRobinCursor++ % count;
    for (std::size_t offset = 0; offset < count; ++offset) {
        auto& instance = m_instances.at(bucket.instanceIds[(start + offset) % count]);
        if ((!expectedInstanceId.empty() && instance.instanceId != expectedInstanceId) ||
            instance.heartbeatDeadline <= now ||
            !instance.descriptor.Supports(instance.policy, selection, inputSize, maxResultSize) ||
            instance.activeInvocations >= instance.policy.maxLiveSessions) {
            continue;
        }
        const auto load = static_cast<long double>(instance.activeInvocations) / instance.policy.maxLiveSessions;
        if (load < lowestLoad) {
            lowestLoad = load;
            selected = &instance;
        }
    }
    if (!selected) {
        return std::nullopt;
    }
    node_execution::PluginTarget target{selected->instanceId, selected->rpcEndpoint, selected->descriptor};
    ++selected->activeInvocations;
    return target;
}
void PluginCatalog::Release(const node_execution::PluginTarget& target) noexcept
{
    const auto found = m_instances.find(target.instanceId);
    if (found != m_instances.end() && found->second.rpcEndpoint == target.rpcEndpoint &&
        found->second.activeInvocations > 0) {
        --found->second.activeInvocations;
        return;
    }
    const auto retired = m_retiredInstances.find(target.instanceId);
    if (retired != m_retiredInstances.end() && retired->second.rpcEndpoint == target.rpcEndpoint &&
        retired->second.activeInvocations > 0) {
        --retired->second.activeInvocations;
        if (retired->second.activeInvocations == 0) {
            m_retiredInstances.erase(retired);
        }
    }
}

bool PluginCatalog::Contains(const node_execution::RuntimeToken& token, node_execution::TimePoint now) const
{
    const auto found = m_instances.find(token.instanceId);
    return found != m_instances.end() && found->second.heartbeatDeadline > now && MatchesToken(found->second, token);
}

std::optional<node_execution::PluginInstance> PluginCatalog::Find(
    std::string_view instanceId, node_execution::TimePoint now
) const
{
    const auto instanceIterator = m_instances.find(std::string(instanceId));
    if (instanceIterator == m_instances.end() || instanceIterator->second.heartbeatDeadline <= now) {
        return std::nullopt;
    }
    return instanceIterator->second;
}

node_execution::PluginProjection PluginCatalog::Capture(node_execution::TimePoint now) const
{
    node_execution::PluginProjection projection;
    projection.plugins.reserve(m_instances.size());
    for (const auto& [instanceId, instance] : m_instances) {
        (void)instanceId;
        if (instance.heartbeatDeadline > now) {
            projection.plugins.push_back(instance);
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

std::vector<node_execution::PluginRemoved> PluginCatalog::Clear(node_execution::PluginRemovalReason reason)
{
    std::vector<node_execution::PluginRemoved> removed;
    removed.reserve(m_instances.size());
    for (const auto& entry : m_instances) {
        removed.push_back({entry.second, reason});
        if (entry.second.activeInvocations != 0) {
            m_retiredInstances[entry.first] = entry.second;
        }
    }
    m_instances.clear();
    m_pluginsByRelease.clear();
    return removed;
}

std::size_t PluginCatalog::Count(node_execution::TimePoint now) const
{
    return static_cast<std::size_t>(std::count_if(m_instances.begin(), m_instances.end(), [&now](const auto& entry) {
        return entry.second.heartbeatDeadline > now;
    }));
}

std::vector<node_execution::PluginRemoved> PluginCatalog::Expire(node_execution::TimePoint now)
{
    std::vector<std::string> expiredInstanceIds;
    for (const auto& [instanceId, instance] : m_instances) {
        if (instance.heartbeatDeadline <= now) {
            expiredInstanceIds.push_back(instanceId);
        }
    }
    // 字典序排序保证移除通知顺序确定，便于测试断言与日志比对
    std::sort(expiredInstanceIds.begin(), expiredInstanceIds.end());

    std::vector<node_execution::PluginRemoved> removed;
    removed.reserve(expiredInstanceIds.size());
    for (const auto& instanceId : expiredInstanceIds) {
        removed.push_back({m_instances.at(instanceId), node_execution::PluginRemovalReason::kHeartbeatTimeout});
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
    RemoveRouteMember(instance->second);
    if (instance->second.activeInvocations != 0) {
        m_retiredInstances[instanceId] = instance->second;
    }
    m_instances.erase(instance);
}

void PluginCatalog::RemoveRouteMember(const node_execution::PluginInstance& instance)
{
    const auto found =
        m_pluginsByRelease.find({instance.descriptor.release.pluginId, instance.descriptor.release.version});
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
