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

bool IsMigrationCompatibleKey(const PluginKey& current, const PluginKey& incoming)
{
    return current.type == incoming.type && current.id == incoming.id &&
           (current.subtype.empty() || incoming.subtype.empty() || current.subtype == incoming.subtype);
}

std::optional<std::string> ValidateCommand(const worker::RegisterPluginCommand& command)
{
    if (command.sessionId.empty()) {
        return "session_id 为空";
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
    return MakeRouteKey(identity.key);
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

    const std::string routeKey = BuildRouteKey(command.identity);

    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto now = Now();

    auto existingIterator = m_instances.find(command.sessionId);
    if (existingIterator != m_instances.end()) {
        if (!IsSameCommand(existingIterator->second, command)) {
            return {RegisterStatus::kConflict, "session_id 已被其他插件实例使用", existingIterator->second};
        }
        const worker::PluginInstance beforeMerge = existingIterator->second;
        const std::string oldRouteKey = BuildRouteKey(beforeMerge.identity);
        MergeCommandLocked(existingIterator->second, command);
        const std::string newRouteKey = BuildRouteKey(existingIterator->second.identity);
        if (oldRouteKey != newRouteKey) {
            auto& oldInstances = m_routeToInstances[oldRouteKey];
            oldInstances.erase(std::remove(oldInstances.begin(), oldInstances.end(), command.sessionId),
                               oldInstances.end());
            if (oldInstances.empty()) {
                m_routeToInstances.erase(oldRouteKey);
                m_routeCursor.erase(oldRouteKey);
            }
            m_routeToInstances[newRouteKey].push_back(command.sessionId);
        }
        m_endpointOwners[command.rpcEndpoint] = existingIterator->second.identity.key;
        existingIterator->second.heartbeatDeadline = now + m_options.heartbeatTimeout;
        const auto& merged = existingIterator->second;
        const bool enriched = oldRouteKey != newRouteKey || beforeMerge.identity.name != merged.identity.name;
        return {enriched ? RegisterStatus::kRegistered : RegisterStatus::kIdempotent,
                enriched ? "注册信息已补全" : "幂等重复注册", merged};
    }

    auto ownerIterator = m_endpointOwners.find(command.rpcEndpoint);
    if (ownerIterator != m_endpointOwners.end() &&
        !IsMigrationCompatibleKey(ownerIterator->second, command.identity.key)) {
        return {RegisterStatus::kConflict, "rpc_endpoint 已由其他 PluginKey 占用", {}};
    }
    if (ownerIterator != m_endpointOwners.end() && ownerIterator->second.subtype.empty() &&
        !command.identity.key.subtype.empty()) {
        ownerIterator->second = command.identity.key;
    }

    if (HasIdentityConflict(command.identity)) {
        return {RegisterStatus::kConflict, "同一 PluginKey 的静态身份不一致", {}};
    }

    std::optional<worker::PluginRemoved> replaced;
    const auto endpointIterator = m_endpointToInstance.find(command.rpcEndpoint);
    if (endpointIterator != m_endpointToInstance.end()) {
        const auto occupantIterator = m_instances.find(endpointIterator->second);
        if (occupantIterator != m_instances.end()) {
            replaced = worker::PluginRemoved{occupantIterator->second, worker::PluginRemovalReason::kRuntimeReplaced};
            RemoveInstanceLocked(occupantIterator->first);
        }
    }

    worker::PluginInstance instance;
    instance.identity = command.identity;
    instance.sessionId = command.sessionId;
    instance.rpcEndpoint = command.rpcEndpoint;
    instance.heartbeatDeadline = now + m_options.heartbeatTimeout;

    m_endpointOwners.emplace(instance.rpcEndpoint, instance.identity.key);
    AddInstanceLocked(instance);
    INFOLOG("Plugin 实例已注册: route_key=%s session_id=%s endpoint=%s", routeKey.c_str(), instance.sessionId.c_str(),
            instance.rpcEndpoint.c_str());
    return {RegisterStatus::kRegistered, "注册成功", std::move(instance), std::move(replaced)};
}

bool PluginDirectory::Touch(const worker::RuntimeToken& expected)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto now = Now();
    const auto instanceIterator = m_instances.find(expected.sessionId);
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
    const auto instanceIterator = m_instances.find(expected.sessionId);
    if (instanceIterator == m_instances.end() || !MatchesToken(instanceIterator->second, expected)) {
        return std::nullopt;
    }
    worker::PluginRemoved removed;
    removed.instance = instanceIterator->second;
    removed.reason = reason;
    RemoveInstanceLocked(instanceIterator->first);
    return removed;
}

std::optional<worker::PluginRemoved> PluginDirectory::Evict(const worker::RuntimeToken& expected,
                                                            worker::PluginRemovalReason reason)
{
    return Remove(expected, reason);
}

std::optional<worker::PluginTarget> PluginDirectory::Select(std::string_view routeKey)
{
    const auto instance = SelectInstance(routeKey);
    if (!instance.has_value()) {
        return std::nullopt;
    }
    return worker::PluginTarget{instance->sessionId, instance->rpcEndpoint};
}

std::optional<worker::PluginInstance> PluginDirectory::SelectInstance(std::string_view routeKey)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto now = Now();

    const std::string routeKeyStr(routeKey);
    const auto routeIterator = m_routeToInstances.find(routeKeyStr);
    if (routeIterator == m_routeToInstances.end()) {
        return std::nullopt;
    }

    std::vector<std::string> candidates;
    for (const auto& sessionId : routeIterator->second) {
        const auto instanceIterator = m_instances.find(sessionId);
        if (instanceIterator != m_instances.end() && instanceIterator->second.heartbeatDeadline > now) {
            candidates.push_back(sessionId);
        }
    }
    if (candidates.empty()) {
        return std::nullopt;
    }

    std::size_t& cursor = m_routeCursor[routeKeyStr];
    const std::string& selectedId = candidates[cursor % candidates.size()];
    ++cursor;

    const auto& selectedInstance = m_instances.at(selectedId);
    return selectedInstance;
}

std::optional<worker::PluginInstance> PluginDirectory::Find(std::string_view sessionId) const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto instanceIterator = m_instances.find(std::string(sessionId));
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
    for (const auto& entry : m_instances) {
        if (entry.second.heartbeatDeadline > now) {
            projection.plugins.push_back(entry.second);
        }
    }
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
    m_endpointToInstance.clear();
    m_endpointOwners.clear();
    m_routeToInstances.clear();
    m_routeCursor.clear();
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
    std::vector<worker::PluginRemoved> removed;
    for (auto iterator = m_instances.begin(); iterator != m_instances.end();) {
        if (iterator->second.heartbeatDeadline > now) {
            ++iterator;
            continue;
        }
        removed.push_back({iterator->second, worker::PluginRemovalReason::kHeartbeatTimeout});
        const std::string sessionId = iterator->first;
        ++iterator;
        RemoveInstanceLocked(sessionId);
    }
    return removed;
}

void PluginDirectory::AddInstanceLocked(const worker::PluginInstance& instance)
{
    const std::string routeKey = BuildRouteKey(instance.identity);
    m_instances.emplace(instance.sessionId, instance);
    m_endpointToInstance[instance.rpcEndpoint] = instance.sessionId;
    m_routeToInstances[routeKey].push_back(instance.sessionId);
}

void PluginDirectory::RemoveInstanceLocked(const std::string& sessionId)
{
    const auto instanceIterator = m_instances.find(sessionId);
    if (instanceIterator == m_instances.end()) {
        return;
    }
    const auto& instance = instanceIterator->second;
    const std::string routeKey = BuildRouteKey(instance.identity);

    const auto endpointIterator = m_endpointToInstance.find(instance.rpcEndpoint);
    if (endpointIterator != m_endpointToInstance.end() && endpointIterator->second == sessionId) {
        m_endpointToInstance.erase(endpointIterator);
    }

    auto routeIterator = m_routeToInstances.find(routeKey);
    if (routeIterator != m_routeToInstances.end()) {
        auto& sessionIds = routeIterator->second;
        sessionIds.erase(std::remove(sessionIds.begin(), sessionIds.end(), sessionId), sessionIds.end());
        if (sessionIds.empty()) {
            m_routeToInstances.erase(routeIterator);
            m_routeCursor.erase(routeKey);
        }
    }

    m_instances.erase(instanceIterator);
}

bool PluginDirectory::MatchesToken(const worker::PluginInstance& instance, const worker::RuntimeToken& token) const
{
    return instance.sessionId == token.sessionId && instance.rpcEndpoint == token.rpcEndpoint;
}

bool PluginDirectory::HasIdentityConflict(const worker::PluginInfo& identity) const
{
    const auto now = Now();
    for (const auto& [sessionId, instance] : m_instances) {
        (void)sessionId;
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
    const auto& current = instance.identity;
    const auto& incoming = command.identity;
    const bool namesCompatible = current.name.empty() || incoming.name.empty() || current.name == incoming.name;
    return instance.rpcEndpoint == command.rpcEndpoint && IsMigrationCompatibleKey(current.key, incoming.key) &&
           namesCompatible;
}

void PluginDirectory::MergeCommandLocked(worker::PluginInstance& instance, const worker::RegisterPluginCommand& command)
{
    if (instance.identity.key.subtype.empty()) {
        instance.identity.key.subtype = command.identity.key.subtype;
    }
    if (instance.identity.name.empty()) {
        instance.identity.name = command.identity.name;
    }
}

}  // namespace dcp
