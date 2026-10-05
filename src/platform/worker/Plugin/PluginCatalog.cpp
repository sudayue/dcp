/**
 * @file PluginCatalog.cpp
 * @brief Worker Plugin 唯一状态权威实现（C09.1-04 identity-only）
 */

#include "PluginCatalog.h"

#include <algorithm>
#include <limits>
#include <utility>

namespace dcp {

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
}

RegisterResult PluginCatalog::ReplaceVerified(const worker::RegisterPluginCommand& command, worker::TimePoint now)
{
    if (const auto error = ValidatePluginDescriptor(command.descriptor)) {
        return {RegisterStatus::kInvalid, *error, {}};
    }
    if (command.instanceId.empty() || command.rpcEndpoint.empty() || command.instanceName.empty()) {
        return {RegisterStatus::kInvalid, "实例标识、端点或展示名称为空", {}};
    }
    const auto existing = m_instances.find(command.instanceId);
    if (existing != m_instances.end()) {
        if (existing->second.rpcEndpoint != command.rpcEndpoint || existing->second.descriptor != command.descriptor ||
            existing->second.instanceName != command.instanceName) {
            return {RegisterStatus::kConflict, "同一实例不能更换发布描述、容量或端点", existing->second};
        }
        existing->second.heartbeatDeadline = now + m_options.heartbeatTimeout;
        return {RegisterStatus::kIdempotent, "幂等重复注册", existing->second};
    }
    std::optional<worker::PluginRemoved> replaced;
    for (const auto& [instanceId, instance] : m_instances) {
        (void)instanceId;
        if (instance.heartbeatDeadline <= now) {
            continue;
        }
        const auto& descriptor = instance.descriptor;
        if (descriptor.pluginId == command.descriptor.pluginId && descriptor.version == command.descriptor.version &&
            !IsSamePluginDefinition(descriptor, command.descriptor)) {
            return {RegisterStatus::kConflict, "相同插件版本的内容摘要或业务合同不一致", {}};
        }
        if (instance.rpcEndpoint == command.rpcEndpoint) {
            if (descriptor.pluginId != command.descriptor.pluginId) {
                return {RegisterStatus::kConflict, "端点已由其他插件占用", {}};
            }
            replaced = worker::PluginRemoved{instance, worker::PluginRemovalReason::kRuntimeReplaced};
        }
    }
    if (replaced) {
        RemoveInstance(replaced->instance.instanceId);
    }
    worker::PluginInstance instance;
    instance.descriptor = command.descriptor;
    instance.instanceId = command.instanceId;
    instance.instanceName = command.instanceName;
    instance.rpcEndpoint = command.rpcEndpoint;
    instance.heartbeatDeadline = now + m_options.heartbeatTimeout;
    m_instances.emplace(instance.instanceId, instance);
    auto& bucket = m_pluginsByRelease[{instance.descriptor.pluginId, instance.descriptor.version}];
    const auto insertion = std::lower_bound(bucket.instanceIds.begin(), bucket.instanceIds.end(), instance.instanceId);
    bucket.instanceIds.insert(insertion, instance.instanceId);
    return {RegisterStatus::kRegistered, "注册成功", std::move(instance), std::move(replaced)};
}

bool PluginCatalog::Touch(const worker::RuntimeToken& expected, worker::TimePoint now)
{
    const auto instanceIterator = m_instances.find(expected.instanceId);
    if (instanceIterator == m_instances.end() || !MatchesToken(instanceIterator->second, expected) ||
        instanceIterator->second.heartbeatDeadline <= now) {
        return false;
    }
    instanceIterator->second.heartbeatDeadline = now + m_options.heartbeatTimeout;
    return true;
}

std::optional<worker::PluginRemoved> PluginCatalog::Remove(
    const worker::RuntimeToken& expected, worker::PluginRemovalReason reason
)
{
    const auto instanceIterator = m_instances.find(expected.instanceId);
    if (instanceIterator == m_instances.end() || !MatchesToken(instanceIterator->second, expected)) {
        return std::nullopt;
    }
    worker::PluginRemoved removed;
    removed.instance = instanceIterator->second;
    removed.reason = reason;
    RemoveInstance(instanceIterator->first);
    return removed;
}

std::optional<worker::PluginTarget> PluginCatalog::Select(
    const PluginSelection& selection, std::size_t inputBytes, std::size_t maxResultBytes, worker::TimePoint now
)
{
    const auto instance = SelectInstance(selection, inputBytes, maxResultBytes, now);
    if (!instance) {
        return std::nullopt;
    }
    return worker::PluginTarget{instance->instanceId, instance->rpcEndpoint, instance->descriptor};
}

std::optional<worker::PluginTarget> PluginCatalog::Reserve(
    const PluginSelection& selection, std::size_t inputBytes, std::size_t maxResultBytes, worker::TimePoint now
)
{
    const auto found = m_pluginsByRelease.find({selection.pluginId, selection.version});
    if (found == m_pluginsByRelease.end() || maxResultBytes == 0) {
        return std::nullopt;
    }
    auto& bucket = found->second;
    const auto count = bucket.instanceIds.size();
    if (count == 0) {
        return std::nullopt;
    }
    worker::PluginInstance* selected = nullptr;
    long double lowestLoad = std::numeric_limits<long double>::max();
    const auto start = bucket.roundRobinCursor++ % count;
    for (std::size_t offset = 0; offset < count; ++offset) {
        auto& instance = m_instances.at(bucket.instanceIds[(start + offset) % count]);
        const auto& limits = instance.descriptor.limits;
        if (instance.heartbeatDeadline <= now || !MatchesPlugin(instance.descriptor, selection) ||
            inputBytes > limits.maxInputBytes || maxResultBytes > limits.maxResultBytes ||
            instance.activeInvocations >= static_cast<std::size_t>(limits.maxRunning) + limits.maxQueued) {
            continue;
        }
        const auto load = static_cast<long double>(instance.activeInvocations) / limits.maxRunning;
        if (load < lowestLoad) {
            lowestLoad = load;
            selected = &instance;
        }
    }
    if (!selected) {
        return std::nullopt;
    }
    worker::PluginTarget target{selected->instanceId, selected->rpcEndpoint, selected->descriptor};
    ++selected->activeInvocations;
    return target;
}
void PluginCatalog::Release(const worker::RuntimeToken& target)
{
    const auto found = m_instances.find(target.instanceId);
    if (found != m_instances.end() && MatchesToken(found->second, target) && found->second.activeInvocations > 0) {
        --found->second.activeInvocations;
    }
}

std::optional<worker::PluginInstance> PluginCatalog::SelectInstance(
    const PluginSelection& selection, std::size_t inputBytes, std::size_t maxResultBytes, worker::TimePoint now
)
{
    const auto found = m_pluginsByRelease.find({selection.pluginId, selection.version});
    if (found == m_pluginsByRelease.end() || maxResultBytes == 0) {
        return std::nullopt;
    }
    auto& bucket = found->second;
    const auto eligible = [this, now, &selection, inputBytes, maxResultBytes](const std::string& instanceId) {
        const auto foundInstance = m_instances.find(instanceId);
        if (foundInstance == m_instances.end()) {
            return false;
        }
        const auto& instance = foundInstance->second;
        return instance.heartbeatDeadline > now && MatchesPlugin(instance.descriptor, selection) &&
               inputBytes <= instance.descriptor.limits.maxInputBytes &&
               maxResultBytes <= instance.descriptor.limits.maxResultBytes;
    };
    const auto count =
        static_cast<std::size_t>(std::count_if(bucket.instanceIds.begin(), bucket.instanceIds.end(), eligible));
    if (count == 0) {
        return std::nullopt;
    }
    auto index = bucket.roundRobinCursor++ % count;
    for (const auto& instanceId : bucket.instanceIds) {
        if (!eligible(instanceId)) {
            continue;
        }
        if (index == 0) {
            return m_instances.at(instanceId);
        }
        --index;
    }
    return std::nullopt;
}

bool PluginCatalog::Contains(const worker::RuntimeToken& token, worker::TimePoint now) const
{
    const auto found = m_instances.find(token.instanceId);
    return found != m_instances.end() && found->second.heartbeatDeadline > now && MatchesToken(found->second, token);
}

std::optional<worker::PluginInstance> PluginCatalog::Find(std::string_view instanceId, worker::TimePoint now) const
{
    const auto instanceIterator = m_instances.find(std::string(instanceId));
    if (instanceIterator == m_instances.end() || instanceIterator->second.heartbeatDeadline <= now) {
        return std::nullopt;
    }
    return instanceIterator->second;
}

worker::PluginProjection PluginCatalog::Capture(worker::TimePoint now) const
{
    worker::PluginProjection projection;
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
        [](const worker::PluginInstance& left, const worker::PluginInstance& right) {
            return left.instanceId < right.instanceId;
        }
    );
    return projection;
}

std::vector<worker::PluginRemoved> PluginCatalog::Clear(worker::PluginRemovalReason reason)
{
    std::vector<worker::PluginRemoved> removed;
    removed.reserve(m_instances.size());
    for (const auto& entry : m_instances) {
        removed.push_back({entry.second, reason});
    }
    m_instances.clear();
    m_pluginsByRelease.clear();
    return removed;
}

std::size_t PluginCatalog::Count(worker::TimePoint now) const
{
    return static_cast<std::size_t>(std::count_if(m_instances.begin(), m_instances.end(), [&now](const auto& entry) {
        return entry.second.heartbeatDeadline > now;
    }));
}

std::vector<worker::PluginRemoved> PluginCatalog::Expire(worker::TimePoint now)
{
    std::vector<std::string> expiredInstanceIds;
    for (const auto& [instanceId, instance] : m_instances) {
        if (instance.heartbeatDeadline <= now) {
            expiredInstanceIds.push_back(instanceId);
        }
    }
    // 字典序排序保证移除通知顺序确定，便于测试断言与日志比对
    std::sort(expiredInstanceIds.begin(), expiredInstanceIds.end());

    std::vector<worker::PluginRemoved> removed;
    removed.reserve(expiredInstanceIds.size());
    for (const auto& instanceId : expiredInstanceIds) {
        removed.push_back({m_instances.at(instanceId), worker::PluginRemovalReason::kHeartbeatTimeout});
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
    m_instances.erase(instance);
}

void PluginCatalog::RemoveRouteMember(const worker::PluginInstance& instance)
{
    const auto found = m_pluginsByRelease.find({instance.descriptor.pluginId, instance.descriptor.version});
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

bool PluginCatalog::MatchesToken(const worker::PluginInstance& instance, const worker::RuntimeToken& token) const
{
    return instance.instanceId == token.instanceId && instance.rpcEndpoint == token.rpcEndpoint;
}

}  // namespace dcp
