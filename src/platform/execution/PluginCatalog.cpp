/**
 * @file PluginCatalog.cpp
 * @brief 执行节点插件实例、登记会话、实时路由与容量信用的值规则。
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
node_execution::PluginRegistrationToken InstanceToken(const node_execution::PluginInstance& instance)
{
    return {instance.rpcEndpoint, instance.instanceId, instance.registrationSessionId};
}

// 已由实例 UUID 索引定位；登记一致性只比较冻结信息，不包含心跳或在途数量。
bool MatchesRegistration(const node_execution::PluginInstance& instance, const PluginInstanceAdvertisement& command)
{
    return instance.rpcEndpoint == command.rpcEndpoint && instance.instanceName == command.instanceName &&
           instance.advertisement == command.advertisement && instance.processId == command.processId &&
           instance.processStartTicks == command.processStartTicks;
}
void LimitInput(PluginAdvertisement& advertisement, std::size_t maxInputSize)
{
    for (auto& capability : advertisement.enabledOperations) {
        capability.maxInputBytes = std::min(capability.maxInputBytes, maxInputSize);
    }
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

node_execution::BeginRegistrationResult PluginCatalog::BeginRegistration(
    node_execution::PluginRegistrationAttempt attempt, std::string newSessionId, node_execution::TimePoint now
)
{
    ExpirePending(now);
    if (attempt.instanceId.empty() || attempt.rpcEndpoint.empty() || attempt.attemptId.empty() ||
        newSessionId.empty()) {
        return {false, "登记尝试的实例、端点或标识为空", {}};
    }
    for (const auto& [sessionId, pending] : m_pendingRegistrations) {
        if (pending.attempt.attemptId == attempt.attemptId) {
            if (pending.attempt.instanceId != attempt.instanceId ||
                pending.attempt.rpcEndpoint != attempt.rpcEndpoint) {
                return {false, "登记尝试不能更换实例或端点", {}};
            }
            return {true, "幂等登记尝试", sessionId};
        }
    }
    for (const auto& [id, record] : m_instances) {
        const auto& instance = record.instance;
        if (instance.heartbeatDeadline > now &&
            (instance.rpcEndpoint == attempt.rpcEndpoint || id == attempt.instanceId)) {
            return {false, "实例或端点已有有效登记会话", {}};
        }
        if (instance.registrationSessionId == newSessionId) {
            return {false, "登记票据冲突", {}};
        }
    }
    if (m_pendingRegistrations.size() >= kMaxPendingRegistrations) {
        return {false, "待提交登记容量已满", {}};
    }
    auto result = node_execution::BeginRegistrationResult{true, "允许提交登记", newSessionId};
    const auto inserted = m_pendingRegistrations.emplace(
        std::move(newSessionId), PendingRegistration{std::move(attempt), now + kRegistrationTimeout}
    );
    if (!inserted.second) {
        return {false, "登记票据冲突", {}};
    }
    return result;
}

RegisterResult PluginCatalog::RegisterPlugin(
    std::string_view sessionId, PluginInstanceAdvertisement command, node_execution::TimePoint now
)
{
    if (const auto error = command.advertisement.Validate()) {
        return {RegisterStatus::kInvalid, *error, {}};
    }
    if (sessionId.empty() || command.instanceId.empty() || command.rpcEndpoint.empty() ||
        command.instanceName.empty()) {
        return {RegisterStatus::kInvalid, "登记会话、实例标识、端点或展示名称为空", {}};
    }
    const auto existing = m_instances.find(command.instanceId);
    if (existing != m_instances.end()) {
        const auto& instance = existing->second.instance;
        if (instance.registrationSessionId == sessionId && instance.heartbeatDeadline > now) {
            if (!MatchesRegistration(instance, command)) {
                return {RegisterStatus::kConflict, "同一会话不能更换冻结声明", InstanceToken(instance)};
            }
            return {RegisterStatus::kIdempotent, "幂等重复登记，不延长租约", InstanceToken(instance)};
        }
        if (instance.heartbeatDeadline > now || instance.rpcEndpoint != command.rpcEndpoint) {
            return {RegisterStatus::kConflict, "实例已有其他会话或端点", {}};
        }
    }
    const auto pending = m_pendingRegistrations.find(std::string(sessionId));
    if (pending == m_pendingRegistrations.end() || pending->second.deadline <= now ||
        pending->second.attempt.instanceId != command.instanceId ||
        pending->second.attempt.rpcEndpoint != command.rpcEndpoint) {
        return {RegisterStatus::kConflict, "登记票据未知、过期或与实例不匹配", {}};
    }
    std::optional<std::string> replacedInstanceId;
    for (const auto& [instanceId, record] : m_instances) {
        const auto& instance = record.instance;
        const bool live = instance.heartbeatDeadline > now;
        const auto& descriptor = instance.advertisement.contract;
        if (live && descriptor.release.pluginId == command.advertisement.contract.release.pluginId &&
            ComparePluginVersions(descriptor.release.version, command.advertisement.contract.release.version) == 0 &&
            !(descriptor == command.advertisement.contract)) {
            return {RegisterStatus::kConflict, "同语义版本的发布文本或业务合同不一致", {}};
        }
        if (instance.rpcEndpoint == command.rpcEndpoint) {
            if (live) {
                return {RegisterStatus::kConflict, "端点已有有效登记会话", {}};
            }
            replacedInstanceId = instanceId;
        }
    }
    if (existing == m_instances.end() && !replacedInstanceId && m_instances.size() >= kMaxEndpointIdentities) {
        return {RegisterStatus::kConflict, "当前插件登记容量已满", {}};
    }
    const auto retired = m_retiredInstances.find(command.instanceId);
    if (retired != m_retiredInstances.end() && retired->second.rpcEndpoint != command.rpcEndpoint) {
        return {RegisterStatus::kConflict, "同一进程尚有未退出调用，不能更换端点", {}};
    }
    node_execution::PluginInstance instance;
    instance.advertisement = std::move(command.advertisement);
    instance.instanceId = std::move(command.instanceId);
    instance.instanceName = std::move(command.instanceName);
    instance.processId = command.processId;
    instance.processStartTicks = command.processStartTicks;
    instance.rpcEndpoint = std::move(command.rpcEndpoint);
    instance.registrationSessionId = sessionId;
    instance.heartbeatDeadline = now + m_options.heartbeatTimeout;
    if (existing != m_instances.end()) {
        instance.activeInvocations = existing->second.instance.activeInvocations;
    } else if (retired != m_retiredInstances.end()) {
        instance.activeInvocations = retired->second.active;
    }
    auto result = CommitRegistration(std::move(instance), std::move(replacedInstanceId));
    // 一个端点只有一份活动会话；并发 Begin 获得的其他票据不再有提交资格。
    for (auto iterator = m_pendingRegistrations.begin(); iterator != m_pendingRegistrations.end();) {
        if (iterator->second.attempt.rpcEndpoint == result.instance.rpcEndpoint) {
            iterator = m_pendingRegistrations.erase(iterator);
        } else {
            ++iterator;
        }
    }
    return result;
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
    if (own == ids.end() || *own != instance.instanceId) {
        ids.insert(own, instance.instanceId);
    }
    decltype(m_instances) preparedInstances;
    auto token = InstanceToken(instance);
    preparedInstances.emplace(token.instanceId, InstanceRecord{std::move(instance)});
    decltype(m_retiredInstances) preparedRetired;
    if (previous && previous->instance.instanceId != token.instanceId && previous->instance.activeInvocations != 0) {
        preparedRetired.emplace(
            previous->instance.instanceId,
            RetiredInvocations{previous->instance.rpcEndpoint, previous->instance.activeInvocations}
        );
    }
    std::optional<node_execution::PluginRemoved> replaced;
    if (previous) {
        replaced = node_execution::PluginRemoved{
            InstanceToken(previous->instance), node_execution::PluginRemovalReason::kHeartbeatTimeout
        };
    }
    RegisterResult result{RegisterStatus::kRegistered, "注册成功", std::move(token), std::move(replaced)};
    m_instances.reserve(m_instances.size() + 1);
    m_retiredInstances.reserve(m_retiredInstances.size() + preparedRetired.size());

    // 默认字符串散列及比较不抛异常；容量已准备，节点转移和 vector::swap 不再分配。
    m_instances.erase(result.instance.instanceId);
    if (replacedInstanceId) {
        m_instances.erase(*replacedInstanceId);
    }
    m_instances.insert(preparedInstances.extract(result.instance.instanceId));
    m_retiredInstances.erase(result.instance.instanceId);
    if (!preparedRetired.empty()) {
        m_retiredInstances.insert(preparedRetired.extract(preparedRetired.begin()));
    }
    while (!preparedRoutes.empty()) {
        auto prepared = preparedRoutes.begin();
        const auto current = m_pluginsByRelease.find(prepared->first);
        if (prepared->second.instanceIds.empty()) {
            if (current != m_pluginsByRelease.end()) {
                m_pluginsByRelease.erase(current);
            }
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

bool PluginCatalog::Touch(const node_execution::PluginRegistrationToken& expected, node_execution::TimePoint now)
{
    const auto instanceIterator = m_instances.find(expected.instanceId);
    if (instanceIterator == m_instances.end() ||
        instanceIterator->second.instance.rpcEndpoint != expected.rpcEndpoint ||
        instanceIterator->second.instance.registrationSessionId != expected.sessionId ||
        instanceIterator->second.instance.heartbeatDeadline <= now) {
        return false;
    }
    instanceIterator->second.instance.heartbeatDeadline = now + m_options.heartbeatTimeout;
    return true;
}

std::optional<node_execution::PluginRemoved> PluginCatalog::Remove(
    const node_execution::PluginRegistrationToken& expected, node_execution::PluginRemovalReason reason
)
{
    const auto instanceIterator = m_instances.find(expected.instanceId);
    if (instanceIterator == m_instances.end() ||
        instanceIterator->second.instance.rpcEndpoint != expected.rpcEndpoint ||
        instanceIterator->second.instance.registrationSessionId != expected.sessionId) {
        return std::nullopt;
    }
    std::vector<node_execution::PluginRemoved> removed{{InstanceToken(instanceIterator->second.instance), reason}};
    RemoveInstances(removed);
    return std::move(removed.front());
}

std::optional<node_execution::PluginTarget> PluginCatalog::Reserve(
    const PluginSelection& selection, std::size_t inputSize, node_execution::TimePoint now,
    std::string_view expectedInstanceId
)
{
    if (inputSize > m_options.maxInputSize) {
        return std::nullopt;
    }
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
        if ((!expectedInstanceId.empty() && instance.instanceId != expectedInstanceId) ||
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
        selected->instanceId, selected->rpcEndpoint, selected->advertisement.contract.release, *selectedOperation,
        selected->registrationSessionId
    };
    target.operation.maxInputBytes = std::min(target.operation.maxInputBytes, m_options.maxInputSize);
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
    return found != m_instances.end() && found->second.instance.heartbeatDeadline > now &&
           MatchesToken(found->second.instance, token);
}

std::optional<node_execution::PluginInstance> PluginCatalog::Find(
    std::string_view instanceId, node_execution::TimePoint now
) const
{
    const auto instanceIterator = m_instances.find(std::string(instanceId));
    if (instanceIterator == m_instances.end() || instanceIterator->second.instance.heartbeatDeadline <= now) {
        return std::nullopt;
    }
    auto instance = instanceIterator->second.instance;
    LimitInput(instance.advertisement, m_options.maxInputSize);
    return instance;
}

node_execution::PluginProjection PluginCatalog::Capture(node_execution::TimePoint now) const
{
    node_execution::PluginProjection projection;
    projection.plugins.reserve(m_instances.size());
    for (const auto& [instanceId, record] : m_instances) {
        (void)instanceId;
        if (record.instance.heartbeatDeadline > now) {
            projection.plugins.push_back(record.instance);
            LimitInput(projection.plugins.back().advertisement, m_options.maxInputSize);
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

std::size_t PluginCatalog::AdvertisementSnapshotBytes(node_execution::TimePoint now) const
{
    std::size_t bytes = sizeof(std::vector<PluginInstanceAdvertisement>);
    for (const auto& [id, record] : m_instances) {
        static_cast<void>(id);
        const auto& instance = record.instance;
        if (instance.heartbeatDeadline <= now) {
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
        if (record.instance.heartbeatDeadline > now) {
            const auto& instance = record.instance;
            result.push_back(
                {instanceId, instance.rpcEndpoint, instance.instanceName, instance.advertisement, instance.processId,
                 instance.processStartTicks}
            );
            LimitInput(result.back().advertisement, m_options.maxInputSize);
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
        removed.push_back({InstanceToken(entry.second.instance), reason});
    }
    RemoveInstances(removed);
    m_pendingRegistrations.clear();
    return removed;
}

std::size_t PluginCatalog::Count(node_execution::TimePoint now) const
{
    return static_cast<std::size_t>(std::count_if(m_instances.begin(), m_instances.end(), [&now](const auto& entry) {
        return entry.second.instance.heartbeatDeadline > now;
    }));
}

std::vector<node_execution::PluginRemoved> PluginCatalog::Expire(node_execution::TimePoint now)
{
    std::vector<node_execution::PluginRemoved> removed;
    removed.reserve(m_instances.size());
    for (const auto& [instanceId, record] : m_instances) {
        static_cast<void>(instanceId);
        if (record.instance.heartbeatDeadline <= now) {
            removed.push_back({InstanceToken(record.instance), node_execution::PluginRemovalReason::kHeartbeatTimeout});
        }
    }
    std::sort(removed.begin(), removed.end(), [](const auto& left, const auto& right) {
        return left.instance.instanceId < right.instance.instanceId;
    });
    RemoveInstances(removed);
    ExpirePending(now);
    return removed;
}

void PluginCatalog::RemoveInstances(const std::vector<node_execution::PluginRemoved>& removed)
{
    if (removed.empty()) {
        return;
    }
    decltype(m_retiredInstances) preparedRetired;
    for (const auto& entry : removed) {
        const auto& instance = m_instances.at(entry.instance.instanceId).instance;
        if (instance.activeInvocations != 0) {
            preparedRetired.emplace(
                instance.instanceId, RetiredInvocations{instance.rpcEndpoint, instance.activeInvocations}
            );
        }
    }
    // 整批事件和退役信用均准备成功后才修改目录；随后转移节点与撤销路由不再分配。
    m_retiredInstances.reserve(m_retiredInstances.size() + preparedRetired.size());
    for (const auto& entry : removed) {
        const auto instance = m_instances.find(entry.instance.instanceId);
        RemoveRouteMember(instance->second.instance);
        m_instances.erase(instance);
    }
    while (!preparedRetired.empty()) {
        m_retiredInstances.insert(preparedRetired.extract(preparedRetired.begin()));
    }
}

bool PluginCatalog::ContainsRegistration(
    const node_execution::PluginRegistrationToken& token, node_execution::TimePoint now
) const
{
    const auto current = m_instances.find(token.instanceId);
    return current != m_instances.end() && current->second.instance.rpcEndpoint == token.rpcEndpoint &&
           current->second.instance.registrationSessionId == token.sessionId &&
           current->second.instance.heartbeatDeadline > now;
}

bool PluginCatalog::HasPendingRegistration(const std::string& sessionId) const
{
    return m_pendingRegistrations.find(sessionId) != m_pendingRegistrations.end();
}

std::string PluginCatalog::PendingSession(
    const node_execution::PluginRegistrationAttempt& attempt, node_execution::TimePoint now
) const
{
    for (const auto& [sessionId, pending] : m_pendingRegistrations) {
        if (pending.deadline > now && pending.attempt.attemptId == attempt.attemptId &&
            pending.attempt.instanceId == attempt.instanceId && pending.attempt.rpcEndpoint == attempt.rpcEndpoint) {
            return sessionId;
        }
    }
    return {};
}

bool PluginCatalog::CancelRegistration(const node_execution::PluginRegistrationToken& expected)
{
    const auto pending = m_pendingRegistrations.find(expected.sessionId);
    if (pending == m_pendingRegistrations.end() || pending->second.attempt.instanceId != expected.instanceId ||
        pending->second.attempt.rpcEndpoint != expected.rpcEndpoint) {
        return false;
    }
    m_pendingRegistrations.erase(pending);
    return true;
}

void PluginCatalog::ExpirePending(node_execution::TimePoint now)
{
    for (auto iterator = m_pendingRegistrations.begin(); iterator != m_pendingRegistrations.end();) {
        if (iterator->second.deadline <= now) {
            iterator = m_pendingRegistrations.erase(iterator);
        } else {
            ++iterator;
        }
    }
}

void PluginCatalog::RemoveRouteMember(const node_execution::PluginInstance& instance)
{
    const auto& release = instance.advertisement.contract.release;
    // 撤销发生在事务提交尾部，不能为临时复合 key 分配字符串。
    const auto found = std::find_if(m_pluginsByRelease.begin(), m_pluginsByRelease.end(), [&](const auto& entry) {
        return entry.first.first == release.pluginId && entry.first.second == release.version;
    });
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
