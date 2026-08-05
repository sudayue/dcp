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

std::optional<std::string> ValidateCommand(const worker::RegisterPluginCommand& command)
{
    if (command.instanceId.empty()) {
        return "instance_id 为空";
    }
    if (command.rpcEndpoint.empty()) {
        return "rpc_endpoint 为空";
    }
    if (command.descriptor.pluginId <= 0) {
        return "plugin_id 必须为正数";
    }
    if (command.descriptor.kind == worker::PluginKind::kHost) {
        if (!command.descriptor.modelInfoJson.empty()) {
            return "Host 插件不能携带模型描述";
        }
        return std::nullopt;
    }
    if (command.descriptor.modelInfoJson.empty()) {
        return "模型插件缺少模型描述";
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
    const char* prefix = descriptor.kind == worker::PluginKind::kHost ? "host" : "model";
    return std::string(prefix) + "/" + std::to_string(descriptor.pluginId);
}

worker::TimePoint PluginDirectory::Now() const
{
    return m_options.clockNow();
}

RegisterResult PluginDirectory::Register(const worker::RegisterPluginCommand& command)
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
        existingIterator->second.leaseDeadline = now + m_options.defaultLeaseTtl;
        existingIterator->second.healthFailures = 0;
        return {RegisterStatus::kIdempotent, "幂等重复注册", existingIterator->second};
    }

    const auto endpointIterator = m_endpointToInstance.find(command.rpcEndpoint);
    if (endpointIterator != m_endpointToInstance.end()) {
        const auto occupantIterator = m_instances.find(endpointIterator->second);
        if (occupantIterator != m_instances.end() && occupantIterator->second.leaseDeadline > now) {
            return {RegisterStatus::kConflict, "rpc_endpoint 已被其他实例占用", occupantIterator->second};
        }
    }

    if (HasDescriptorConflict(command.descriptor)) {
        return {RegisterStatus::kConflict, "同一 plugin_id 的静态身份或合约不一致", {}};
    }

    worker::PluginInstance instance;
    instance.descriptor = command.descriptor;
    instance.instanceId = command.instanceId;
    instance.rpcEndpoint = command.rpcEndpoint;
    instance.processId = command.processId;
    instance.protocolVersion = command.protocolVersion;
    instance.leaseDeadline = now + m_options.defaultLeaseTtl;
    instance.healthFailures = 0;

    AddInstanceLocked(instance);
    INFOLOG("Plugin 实例已注册: route_key=%s instance_id=%s endpoint=%s", routeKey.c_str(), instance.instanceId.c_str(),
            instance.rpcEndpoint.c_str());
    return {RegisterStatus::kRegistered, "注册成功", std::move(instance)};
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

std::optional<worker::PluginRemoved> PluginDirectory::Evict(const worker::PluginLeaseToken& expected,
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

bool PluginDirectory::RecordHealthSuccess(const worker::PluginLeaseToken& expected)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto instanceIterator = m_instances.find(expected.instanceId);
    if (instanceIterator == m_instances.end() || !MatchesToken(instanceIterator->second, expected)) {
        return false;
    }
    instanceIterator->second.healthFailures = 0;
    return true;
}

std::optional<worker::PluginRemoved> PluginDirectory::RecordHealthFailure(const worker::PluginLeaseToken& expected,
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

std::vector<worker::PluginLeaseToken> PluginDirectory::HealthTargets() const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto now = Now();
    std::vector<worker::PluginLeaseToken> targets;
    targets.reserve(m_instances.size());
    for (const auto& entry : m_instances) {
        if (entry.second.leaseDeadline > now) {
            targets.push_back({entry.second.instanceId, entry.second.rpcEndpoint, entry.second.leaseDeadline});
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

bool PluginDirectory::MatchesToken(const worker::PluginInstance& instance, const worker::PluginLeaseToken& token) const
{
    return instance.instanceId == token.instanceId && instance.rpcEndpoint == token.rpcEndpoint &&
           instance.leaseDeadline == token.leaseDeadline;
}

bool PluginDirectory::HasDescriptorConflict(const worker::PluginDescriptor& descriptor) const
{
    const auto now = Now();
    for (const auto& [instanceId, instance] : m_instances) {
        (void)instanceId;
        if (instance.leaseDeadline <= now || instance.descriptor.pluginId != descriptor.pluginId) {
            continue;
        }
        const auto& existingDescriptor = instance.descriptor;
        return existingDescriptor.kind != descriptor.kind ||
               existingDescriptor.contractDigest != descriptor.contractDigest ||
               existingDescriptor.modelInfoJson != descriptor.modelInfoJson ||
               existingDescriptor.capabilities != descriptor.capabilities;
    }
    return false;
}

bool PluginDirectory::IsSameCommand(const worker::PluginInstance& instance,
                                    const worker::RegisterPluginCommand& command) const
{
    return instance.rpcEndpoint == command.rpcEndpoint && instance.descriptor.pluginId == command.descriptor.pluginId &&
           instance.descriptor.kind == command.descriptor.kind &&
           instance.descriptor.contractDigest == command.descriptor.contractDigest &&
           instance.descriptor.modelInfoJson == command.descriptor.modelInfoJson &&
           instance.descriptor.capabilities == command.descriptor.capabilities &&
           instance.processId == command.processId && instance.protocolVersion == command.protocolVersion;
}

}  // namespace dcp
