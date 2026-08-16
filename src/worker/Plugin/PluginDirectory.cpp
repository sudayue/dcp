/**
 * @file PluginDirectory.cpp
 * @brief Worker Plugin 唯一状态权威实现
 */

#include "PluginDirectory.h"

#include <algorithm>
#include <utility>

#include <nlohmann/json.hpp>

#include "Log/Log.h"
#include "Protocol/ProtocolValidation.h"

namespace dcp {

namespace {

bool IsMigrationCompatibleKey(const PluginKey& current, const PluginKey& incoming)
{
    return current.type == incoming.type && current.id == incoming.id &&
           (current.subtype.empty() || incoming.subtype.empty() || current.subtype == incoming.subtype);
}

std::optional<std::string> ValidateCommand(const worker::RegisterPluginCommand& command)
{
    if (command.instanceId.empty()) {
        return "instance_id 为空";
    }
    if (command.rpcEndpoint.empty()) {
        return "rpc_endpoint 为空";
    }
    if (!IsValidPluginKey(command.descriptor.identity.key)) {
        return "PluginKey 非法";
    }
    if (command.descriptor.identity.key.type == worker::PluginKind::kHost) {
        if (!command.descriptor.modelInfoJson.empty()) {
            return "Host 插件不能携带模型描述";
        }
        return std::nullopt;
    }
    if (command.descriptor.modelInfoJson.empty()) {
        return std::nullopt;
    }
    const nlohmann::json modelInfo = nlohmann::json::parse(command.descriptor.modelInfoJson, nullptr, false);
    if (modelInfo.is_discarded() || !modelInfo.is_object()) {
        return "模型描述必须是 JSON object";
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

std::string PluginDirectory::BuildRouteKey(const worker::PluginDescriptor& descriptor)
{
    return MakeRouteKey(descriptor.identity.key);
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

    const std::string routeKey = BuildRouteKey(command.descriptor);

    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto now = Now();

    auto existingIterator = m_instances.find(command.instanceId);
    if (existingIterator != m_instances.end()) {
        if (!IsSameCommand(existingIterator->second, command)) {
            return {RegisterStatus::kConflict, "instance_id 已被其他插件实例使用", existingIterator->second};
        }
        const worker::PluginInstance beforeMerge = existingIterator->second;
        const std::string oldRouteKey = BuildRouteKey(beforeMerge.descriptor);
        MergeCommandLocked(existingIterator->second, command);
        const std::string newRouteKey = BuildRouteKey(existingIterator->second.descriptor);
        if (oldRouteKey != newRouteKey) {
            auto& oldInstances = m_routeToInstances[oldRouteKey];
            oldInstances.erase(std::remove(oldInstances.begin(), oldInstances.end(), command.instanceId),
                               oldInstances.end());
            if (oldInstances.empty()) {
                m_routeToInstances.erase(oldRouteKey);
                m_routeCursor.erase(oldRouteKey);
            }
            m_routeToInstances[newRouteKey].push_back(command.instanceId);
        }
        m_endpointOwners[command.rpcEndpoint] = existingIterator->second.descriptor.identity.key;
        existingIterator->second.leaseDeadline = now + m_options.defaultLeaseTtl;
        existingIterator->second.healthFailures = 0;
        const auto& merged = existingIterator->second;
        const bool enriched =
            oldRouteKey != newRouteKey || beforeMerge.descriptor.identity.name != merged.descriptor.identity.name ||
            beforeMerge.descriptor.contractDigest != merged.descriptor.contractDigest ||
            beforeMerge.descriptor.modelInfoJson != merged.descriptor.modelInfoJson ||
            beforeMerge.descriptor.capabilities != merged.descriptor.capabilities ||
            beforeMerge.processId != merged.processId || beforeMerge.protocolVersion != merged.protocolVersion;
        return {enriched ? RegisterStatus::kRegistered : RegisterStatus::kIdempotent,
                enriched ? "注册信息已补全" : "幂等重复注册", merged};
    }

    auto ownerIterator = m_endpointOwners.find(command.rpcEndpoint);
    if (ownerIterator != m_endpointOwners.end() &&
        !IsMigrationCompatibleKey(ownerIterator->second, command.descriptor.identity.key)) {
        return {RegisterStatus::kConflict, "rpc_endpoint 已由其他 PluginKey 占用", {}};
    }
    if (ownerIterator != m_endpointOwners.end() && ownerIterator->second.subtype.empty() &&
        !command.descriptor.identity.key.subtype.empty()) {
        ownerIterator->second = command.descriptor.identity.key;
    }

    if (HasDescriptorConflict(command.descriptor)) {
        return {RegisterStatus::kConflict, "同一 PluginKey 的静态身份或合约不一致", {}};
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
    instance.descriptor = command.descriptor;
    instance.instanceId = command.instanceId;
    instance.rpcEndpoint = command.rpcEndpoint;
    instance.processId = command.processId;
    instance.protocolVersion = command.protocolVersion;
    instance.leaseDeadline = now + m_options.defaultLeaseTtl;
    instance.healthFailures = 0;

    m_endpointOwners.emplace(instance.rpcEndpoint, instance.descriptor.identity.key);
    AddInstanceLocked(instance);
    INFOLOG("Plugin 实例已注册: route_key=%s instance_id=%s endpoint=%s", routeKey.c_str(), instance.instanceId.c_str(),
            instance.rpcEndpoint.c_str());
    return {RegisterStatus::kRegistered, "注册成功", std::move(instance), std::move(replaced)};
}

RegisterResult PluginDirectory::Register(const worker::RegisterPluginCommand& command)
{
    return ReplaceVerified(command);
}

bool PluginDirectory::Touch(const worker::RuntimeToken& expected)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto now = Now();
    const auto instanceIterator = m_instances.find(expected.instanceId);
    if (instanceIterator == m_instances.end() || !MatchesToken(instanceIterator->second, expected) ||
        instanceIterator->second.leaseDeadline <= now) {
        return false;
    }
    instanceIterator->second.leaseDeadline = now + m_options.defaultLeaseTtl;
    instanceIterator->second.healthFailures = 0;
    return true;
}

bool PluginDirectory::Renew(std::string_view instanceId)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto now = Now();
    const auto instanceIterator = m_instances.find(std::string(instanceId));
    if (instanceIterator == m_instances.end() || instanceIterator->second.leaseDeadline <= now) {
        return false;
    }
    instanceIterator->second.leaseDeadline = now + m_options.defaultLeaseTtl;
    instanceIterator->second.healthFailures = 0;
    return true;
}

std::optional<worker::PluginRemoved> PluginDirectory::Unregister(std::string_view instanceId,
                                                                 worker::PluginRemovalReason reason)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto instanceIterator = m_instances.find(std::string(instanceId));
    if (instanceIterator == m_instances.end()) {
        return std::nullopt;
    }
    worker::PluginRemoved removed;
    removed.instance = instanceIterator->second;
    removed.reason = reason;
    RemoveInstanceLocked(instanceIterator->first);
    return removed;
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

std::optional<worker::PluginRemoved> PluginDirectory::Evict(const worker::RuntimeToken& expected,
                                                            worker::PluginRemovalReason reason)
{
    return Remove(expected, reason);
}

bool PluginDirectory::RecordHealthSuccess(const worker::RuntimeToken& expected)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto instanceIterator = m_instances.find(expected.instanceId);
    if (instanceIterator == m_instances.end() || !MatchesToken(instanceIterator->second, expected)) {
        return false;
    }
    instanceIterator->second.healthFailures = 0;
    return true;
}

std::optional<worker::PluginRemoved> PluginDirectory::RecordHealthFailure(const worker::RuntimeToken& expected,
                                                                          std::uint32_t threshold)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto instanceIterator = m_instances.find(expected.instanceId);
    if (instanceIterator == m_instances.end() || !MatchesToken(instanceIterator->second, expected)) {
        return std::nullopt;
    }
    ++instanceIterator->second.healthFailures;
    if (instanceIterator->second.healthFailures < std::max<std::uint32_t>(1, threshold)) {
        return std::nullopt;
    }
    worker::PluginRemoved removed;
    removed.instance = instanceIterator->second;
    removed.reason = worker::PluginRemovalReason::kHealthCheckFailed;
    RemoveInstanceLocked(instanceIterator->first);
    return removed;
}

std::optional<worker::PluginTarget> PluginDirectory::Select(std::string_view routeKey)
{
    const auto instance = SelectInstance(routeKey);
    if (!instance.has_value()) {
        return std::nullopt;
    }
    return worker::PluginTarget{instance->instanceId, instance->rpcEndpoint};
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
    for (const auto& instanceId : routeIterator->second) {
        const auto instanceIterator = m_instances.find(instanceId);
        if (instanceIterator != m_instances.end() && instanceIterator->second.leaseDeadline > now) {
            candidates.push_back(instanceId);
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

std::optional<worker::PluginInstance> PluginDirectory::Find(std::string_view instanceId) const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto instanceIterator = m_instances.find(std::string(instanceId));
    if (instanceIterator == m_instances.end() || instanceIterator->second.leaseDeadline <= Now()) {
        return std::nullopt;
    }
    return instanceIterator->second;
}

std::vector<worker::RuntimeToken> PluginDirectory::HealthTargets() const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto now = Now();
    std::vector<worker::RuntimeToken> targets;
    targets.reserve(m_instances.size());
    for (const auto& entry : m_instances) {
        if (entry.second.leaseDeadline > now) {
            targets.push_back({entry.second.rpcEndpoint, entry.second.instanceId});
        }
    }
    return targets;
}

worker::PluginProjection PluginDirectory::Capture() const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto now = Now();

    worker::PluginProjection projection;
    projection.plugins.reserve(m_instances.size());
    for (const auto& entry : m_instances) {
        if (entry.second.leaseDeadline > now) {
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
        return entry.second.leaseDeadline > now;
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
        if (iterator->second.leaseDeadline > now) {
            ++iterator;
            continue;
        }
        removed.push_back({iterator->second, worker::PluginRemovalReason::kLeaseExpired});
        const std::string instanceId = iterator->first;
        ++iterator;
        RemoveInstanceLocked(instanceId);
    }
    return removed;
}

void PluginDirectory::AddInstanceLocked(const worker::PluginInstance& instance)
{
    const std::string routeKey = BuildRouteKey(instance.descriptor);
    m_instances.emplace(instance.instanceId, instance);
    m_endpointToInstance[instance.rpcEndpoint] = instance.instanceId;
    m_routeToInstances[routeKey].push_back(instance.instanceId);
}

void PluginDirectory::RemoveInstanceLocked(const std::string& instanceId)
{
    const auto instanceIterator = m_instances.find(instanceId);
    if (instanceIterator == m_instances.end()) {
        return;
    }
    const auto& instance = instanceIterator->second;
    const std::string routeKey = BuildRouteKey(instance.descriptor);

    const auto endpointIterator = m_endpointToInstance.find(instance.rpcEndpoint);
    if (endpointIterator != m_endpointToInstance.end() && endpointIterator->second == instanceId) {
        m_endpointToInstance.erase(endpointIterator);
    }

    auto routeIterator = m_routeToInstances.find(routeKey);
    if (routeIterator != m_routeToInstances.end()) {
        auto& instanceIds = routeIterator->second;
        instanceIds.erase(std::remove(instanceIds.begin(), instanceIds.end(), instanceId), instanceIds.end());
        if (instanceIds.empty()) {
            m_routeToInstances.erase(routeIterator);
            m_routeCursor.erase(routeKey);
        }
    }

    m_instances.erase(instanceIterator);
}

bool PluginDirectory::MatchesToken(const worker::PluginInstance& instance, const worker::RuntimeToken& token) const
{
    return instance.instanceId == token.instanceId && instance.rpcEndpoint == token.rpcEndpoint;
}

bool PluginDirectory::HasDescriptorConflict(const worker::PluginDescriptor& descriptor) const
{
    const auto now = Now();
    for (const auto& [instanceId, instance] : m_instances) {
        (void)instanceId;
        if (instance.leaseDeadline <= now || instance.descriptor.identity.key != descriptor.identity.key) {
            continue;
        }
        const auto& existingDescriptor = instance.descriptor;
        const bool namesConflict = !existingDescriptor.identity.name.empty() && !descriptor.identity.name.empty() &&
                                   existingDescriptor.identity.name != descriptor.identity.name;
        const bool contractsConflict = !existingDescriptor.contractDigest.empty() &&
                                       !descriptor.contractDigest.empty() &&
                                       existingDescriptor.contractDigest != descriptor.contractDigest;
        const bool modelInfoConflict = !existingDescriptor.modelInfoJson.empty() && !descriptor.modelInfoJson.empty() &&
                                       existingDescriptor.modelInfoJson != descriptor.modelInfoJson;
        const bool capabilitiesConflict = !existingDescriptor.capabilities.empty() &&
                                          !descriptor.capabilities.empty() &&
                                          existingDescriptor.capabilities != descriptor.capabilities;
        return namesConflict || contractsConflict || modelInfoConflict || capabilitiesConflict;
    }
    return false;
}

bool PluginDirectory::IsSameCommand(const worker::PluginInstance& instance,
                                    const worker::RegisterPluginCommand& command) const
{
    const auto& current = instance.descriptor;
    const auto& incoming = command.descriptor;
    const bool namesCompatible = current.identity.name.empty() || incoming.identity.name.empty() ||
                                 current.identity.name == incoming.identity.name;
    const bool contractsCompatible = current.contractDigest.empty() || incoming.contractDigest.empty() ||
                                     current.contractDigest == incoming.contractDigest;
    const bool modelInfoCompatible = current.modelInfoJson.empty() || incoming.modelInfoJson.empty() ||
                                     current.modelInfoJson == incoming.modelInfoJson;
    const bool capabilitiesCompatible =
        current.capabilities.empty() || incoming.capabilities.empty() || current.capabilities == incoming.capabilities;
    const bool processCompatible =
        instance.processId == 0 || command.processId == 0 || instance.processId == command.processId;
    const bool protocolCompatible = instance.protocolVersion == 0 || command.protocolVersion == 0 ||
                                    instance.protocolVersion == command.protocolVersion;
    return instance.rpcEndpoint == command.rpcEndpoint &&
           IsMigrationCompatibleKey(current.identity.key, incoming.identity.key) && namesCompatible &&
           contractsCompatible && modelInfoCompatible && capabilitiesCompatible && processCompatible &&
           protocolCompatible;
}

void PluginDirectory::MergeCommandLocked(worker::PluginInstance& instance, const worker::RegisterPluginCommand& command)
{
    if (instance.descriptor.identity.key.subtype.empty()) {
        instance.descriptor.identity.key.subtype = command.descriptor.identity.key.subtype;
    }
    if (instance.descriptor.identity.name.empty()) {
        instance.descriptor.identity.name = command.descriptor.identity.name;
    }
    if (instance.descriptor.contractDigest.empty()) {
        instance.descriptor.contractDigest = command.descriptor.contractDigest;
    }
    if (instance.descriptor.modelInfoJson.empty()) {
        instance.descriptor.modelInfoJson = command.descriptor.modelInfoJson;
    }
    if (instance.descriptor.capabilities.empty()) {
        instance.descriptor.capabilities = command.descriptor.capabilities;
    }
    if (instance.processId == 0) {
        instance.processId = command.processId;
    }
    if (instance.protocolVersion == 0) {
        instance.protocolVersion = command.protocolVersion;
    }
}

}  // namespace dcp
