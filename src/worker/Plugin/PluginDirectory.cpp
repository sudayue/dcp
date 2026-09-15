/**
 * @file PluginDirectory.cpp
 * @brief Worker Plugin 唯一状态权威实现（C09.1-04 identity-only）
 */

#include "PluginDirectory.h"

#include <algorithm>
#include <utility>

#include "Log/Log.h"

namespace dcp {

namespace {

std::optional<std::string> ValidateCommand(const worker::RegisterPluginCommand& command)
{
    if (command.instanceId.empty()) {
        return "instance_id 为空";
    }
    if (command.rpcEndpoint.empty()) {
        return "rpc_endpoint 为空";
    }
    if (!IsValidPluginKey(command.identity.key) || command.identity.name.empty()) {
        return "PluginKey 或名称非法";
    }
    return std::nullopt;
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

PluginDirectory::PluginDirectory(PluginDirectoryOptions options) : m_options(std::move(options))
{
    if (!m_options.clockNow) {
        m_options.clockNow = []() { return std::chrono::steady_clock::now(); };
    }
}

std::string PluginDirectory::BuildRouteKey(const worker::PluginInfo& identity)
{
    return execution_contract::RouteKey::FromPluginKey(identity.key).Value();
}

worker::TimePoint PluginDirectory::Now() const
{
    return m_options.clockNow();
}

RegisterResult PluginDirectory::ReplaceVerified(const worker::RegisterPluginCommand& command)
{
    const std::optional<std::string> validationError = ValidateCommand(command);
    if (validationError.has_value()) {
        return {RegisterStatus::kInvalid, *validationError, {}};
    }

    const execution_contract::RouteKey routeKey = execution_contract::RouteKey::FromPluginKey(command.identity.key);

    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto now = Now();

    auto existingIterator = m_instances.find(command.instanceId);
    if (existingIterator != m_instances.end()) {
        if (!IsSameCommand(existingIterator->second, command)) {
            return {RegisterStatus::kConflict, "instance_id 已被其他插件实例使用", existingIterator->second};
        }
        // v2 权威注册：同 instance_id 的重复注册仅刷新心跳，保持首次注册的静态身份
        existingIterator->second.heartbeatDeadline = now + m_options.heartbeatTimeout;
        return {RegisterStatus::kIdempotent, "幂等重复注册", existingIterator->second};
    }

    if (HasIdentityConflict(command.identity)) {
        return {RegisterStatus::kConflict, "同一 PluginKey 的静态身份不一致", {}};
    }

    // 端口占用以活实例为准：同端口活实例同 Key 则顶替、异 Key 拒绝；
    // 已移除或心跳过期的实例不占用端口，端口随实例消亡即释放
    std::optional<worker::PluginRemoved> replaced;
    std::optional<std::string> replacedInstanceId;
    for (const auto& [instanceId, instance] : m_instances) {
        if (instance.rpcEndpoint != command.rpcEndpoint || instance.heartbeatDeadline <= now) {
            continue;
        }
        if (instance.identity.key != command.identity.key) {
            return {RegisterStatus::kConflict, "rpc_endpoint 已由其他 PluginKey 占用", {}};
        }
        replaced = worker::PluginRemoved{instance, worker::PluginRemovalReason::kRuntimeReplaced};
        replacedInstanceId = instanceId;
        break;
    }
    if (replacedInstanceId.has_value()) {
        RemoveInstanceLocked(*replacedInstanceId);
    }

    worker::PluginInstance instance;
    instance.identity = command.identity;
    instance.instanceId = command.instanceId;
    instance.rpcEndpoint = command.rpcEndpoint;
    instance.heartbeatDeadline = now + m_options.heartbeatTimeout;

    m_instances.emplace(instance.instanceId, instance);
    AddRouteMemberLocked(routeKey, instance.instanceId);
    INFOLOG("Plugin 实例已注册: route_key=%s instance_id=%s endpoint=%s", routeKey.Value().c_str(),
            instance.instanceId.c_str(), instance.rpcEndpoint.c_str());
    return {RegisterStatus::kRegistered, "注册成功", std::move(instance), std::move(replaced)};
}

bool PluginDirectory::Touch(const worker::RuntimeToken& expected)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto now = Now();
    const auto instanceIterator = m_instances.find(expected.instanceId);
    if (instanceIterator == m_instances.end() || !MatchesToken(instanceIterator->second, expected) ||
        instanceIterator->second.heartbeatDeadline <= now) {
        return false;
    }
    instanceIterator->second.heartbeatDeadline = now + m_options.heartbeatTimeout;
    return true;
}

std::optional<worker::PluginRemoved> PluginDirectory::Remove(const worker::RuntimeToken& expected,
                                                             worker::PluginRemovalReason reason)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto instanceIterator = m_instances.find(expected.instanceId);
    if (instanceIterator == m_instances.end() || !MatchesToken(instanceIterator->second, expected)) {
        return std::nullopt;
    }
    worker::PluginRemoved removed;
    removed.instance = instanceIterator->second;
    removed.reason = reason;
    RemoveInstanceLocked(instanceIterator->first);
    return removed;
}

std::optional<worker::PluginTarget> PluginDirectory::Select(const execution_contract::RouteKey& routeKey)
{
    const auto instance = SelectInstance(routeKey);
    if (!instance.has_value()) {
        return std::nullopt;
    }
    return worker::PluginTarget{instance->instanceId, instance->rpcEndpoint};
}

std::optional<worker::PluginInstance> PluginDirectory::SelectInstance(const execution_contract::RouteKey& routeKey)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto now = Now();

    const auto bucketIterator = m_pluginsByRoute.find(routeKey);
    if (bucketIterator == m_pluginsByRoute.end()) {
        return std::nullopt;
    }
    PluginRouteBucket& bucket = bucketIterator->second;
    const auto isOnline = [this, now](const std::string& instanceId) {
        const auto instance = m_instances.find(instanceId);
        return instance != m_instances.end() && instance->second.heartbeatDeadline > now;
    };
    const std::size_t onlineCount =
        static_cast<std::size_t>(std::count_if(bucket.instanceIds.begin(), bucket.instanceIds.end(), isOnline));
    if (onlineCount == 0) {
        bucket.roundRobinCursor = 0;
        return std::nullopt;
    }

    std::size_t selectedOnlineIndex = bucket.roundRobinCursor % onlineCount;
    ++bucket.roundRobinCursor;
    for (const auto& instanceId : bucket.instanceIds) {
        if (!isOnline(instanceId)) {
            continue;
        }
        if (selectedOnlineIndex == 0) {
            return m_instances.at(instanceId);
        }
        --selectedOnlineIndex;
    }
    return std::nullopt;
}

std::optional<worker::PluginInstance> PluginDirectory::Find(std::string_view instanceId) const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto instanceIterator = m_instances.find(std::string(instanceId));
    if (instanceIterator == m_instances.end() || instanceIterator->second.heartbeatDeadline <= Now()) {
        return std::nullopt;
    }
    return instanceIterator->second;
}

worker::PluginProjection PluginDirectory::Capture() const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto now = Now();

    worker::PluginProjection projection;
    projection.plugins.reserve(m_instances.size());
    for (const auto& [instanceId, instance] : m_instances) {
        (void)instanceId;
        if (instance.heartbeatDeadline > now) {
            projection.plugins.push_back(instance);
        }
    }
    // 字典序排序保证投影稳定：实例增删会导致 unordered_map 遍历序变化，进而引发上报指纹抖动
    std::sort(projection.plugins.begin(), projection.plugins.end(),
              [](const worker::PluginInstance& left, const worker::PluginInstance& right) {
                  return left.instanceId < right.instanceId;
              });
    return projection;
}

std::vector<worker::PluginRemoved> PluginDirectory::Clear(worker::PluginRemovalReason reason)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    std::vector<worker::PluginRemoved> removed;
    removed.reserve(m_instances.size());
    for (const auto& entry : m_instances) {
        removed.push_back({entry.second, reason});
    }
    m_instances.clear();
    m_pluginsByRoute.clear();
    return removed;
}

std::size_t PluginDirectory::Count() const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto now = Now();
    return static_cast<std::size_t>(std::count_if(m_instances.begin(), m_instances.end(), [&now](const auto& entry) {
        return entry.second.heartbeatDeadline > now;
    }));
}

std::vector<worker::PluginRemoved> PluginDirectory::Expire()
{
    return Expire(Now());
}

std::vector<worker::PluginRemoved> PluginDirectory::Expire(worker::TimePoint now)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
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
        RemoveInstanceLocked(instanceId);
    }
    return removed;
}

void PluginDirectory::RemoveInstanceLocked(const std::string& instanceId)
{
    const auto instance = m_instances.find(instanceId);
    if (instance == m_instances.end()) {
        return;
    }
    RemoveRouteMemberLocked(instance->second);
    m_instances.erase(instance);
}

void PluginDirectory::AddRouteMemberLocked(const execution_contract::RouteKey& routeKey, const std::string& instanceId)
{
    auto& instanceIds = m_pluginsByRoute[routeKey].instanceIds;
    const auto insertionPoint = std::lower_bound(instanceIds.begin(), instanceIds.end(), instanceId);
    instanceIds.insert(insertionPoint, instanceId);
}

void PluginDirectory::RemoveRouteMemberLocked(const worker::PluginInstance& instance)
{
    const auto routeKey = execution_contract::RouteKey::FromPluginKey(instance.identity.key);
    const auto bucket = m_pluginsByRoute.find(routeKey);
    if (bucket == m_pluginsByRoute.end()) {
        return;
    }
    auto& instanceIds = bucket->second.instanceIds;
    const auto member = std::lower_bound(instanceIds.begin(), instanceIds.end(), instance.instanceId);
    if (member != instanceIds.end() && *member == instance.instanceId) {
        instanceIds.erase(member);
    }
    if (instanceIds.empty()) {
        m_pluginsByRoute.erase(bucket);
    }
}

bool PluginDirectory::MatchesToken(const worker::PluginInstance& instance, const worker::RuntimeToken& token) const
{
    return instance.instanceId == token.instanceId && instance.rpcEndpoint == token.rpcEndpoint;
}

bool PluginDirectory::HasIdentityConflict(const worker::PluginInfo& identity) const
{
    const auto now = Now();
    for (const auto& [instanceId, instance] : m_instances) {
        (void)instanceId;
        if (instance.heartbeatDeadline <= now || instance.identity.key != identity.key) {
            continue;
        }
        if (!instance.identity.name.empty() && !identity.name.empty() && instance.identity.name != identity.name) {
            return true;
        }
    }
    return false;
}

bool PluginDirectory::IsSameCommand(const worker::PluginInstance& instance,
                                    const worker::RegisterPluginCommand& command) const
{
    return instance.rpcEndpoint == command.rpcEndpoint && instance.identity.key == command.identity.key &&
           instance.identity.name == command.identity.name;
}

}  // namespace dcp
