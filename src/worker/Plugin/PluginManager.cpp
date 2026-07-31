/**
 * @file PluginManager.cpp
 * @brief Worker Plugin 子模块统一管理入口实现
 */

#include "PluginManager.h"

#include <algorithm>
#include <utility>

#include "Log/Log.h"
#include "Util/Callback.h"

namespace dcp {

PluginManager::PluginManager(PluginManagerOptions options)
    : m_directory(std::move(options.directory)),
      m_channelPool(std::move(options.channel)),
      m_client(m_channelPool),
      m_healthMonitor(m_directory, m_client, options.health),
      m_registrationService(&m_directory, m_client, options.leaseTtlMs, std::move(options.handshake)),
      m_failureThreshold(std::max<std::uint32_t>(1, options.health.failureThreshold))
{
    m_directory.SetRemovedCallback([this](const PluginRemovedEvent& event) { HandlePluginRemoved(event); });
    m_registrationService.SetPersistCallback([this](const PluginRoute& route) { SavePlugin(route); });
}

PluginManager::~PluginManager()
{
    Stop();
}

bool PluginManager::Start()
{
    std::lock_guard<bthread::Mutex> lock(m_lifecycleMutex);
    if (m_started) {
        return true;
    }
    if (!m_healthMonitor.Start()) {
        m_healthMonitor.Stop();
        return false;
    }
    m_started = true;
    return true;
}

void PluginManager::Stop()
{
    std::lock_guard<bthread::Mutex> lock(m_lifecycleMutex);
    StopMonitoringLocked();
    m_directory.Clear();
    m_channelPool.Clear();
}

void PluginManager::StopMonitoring()
{
    std::lock_guard<bthread::Mutex> lock(m_lifecycleMutex);
    StopMonitoringLocked();
}

void PluginManager::StopMonitoringLocked()
{
    m_healthMonitor.Stop();
    m_started = false;
}

PluginRegistrationService& PluginManager::RegistrationService()
{
    return m_registrationService;
}

bool PluginManager::OpenRuntimeStore(const std::string& databasePath)
{
    auto runtimeStore = std::make_unique<PluginRuntimeStore>();
    if (!runtimeStore->Open(databasePath)) {
        ERRLOG("插件运行数据库初始化失败: path=%s error=%s", databasePath.c_str(), runtimeStore->LastError().c_str());
        return false;
    }
    m_runtimeStore = std::move(runtimeStore);
    return true;
}

void PluginManager::SetAlgorithmsChangedCallback(std::function<void()> callback)
{
    m_registrationService.SetAlgorithmsChangedCallback(std::move(callback));
}

void PluginManager::SetAllowedEndpointHosts(std::vector<std::string> allowedHosts)
{
    m_registrationService.SetAllowedEndpointHosts(std::move(allowedHosts));
}

void PluginManager::SetInstanceRemovedCallback(InstanceRemovedCallback callback)
{
    std::lock_guard<bthread::Mutex> lock(m_callbackMutex);
    m_instanceRemovedCallback = std::move(callback);
}

void PluginManager::ClearInstanceRemovedCallbackAndWait()
{
    std::unique_lock<bthread::Mutex> lock(m_callbackMutex);
    m_instanceRemovedCallback = {};
    m_callbackCondition.wait(lock, [this]() { return m_activeInstanceRemovedCallbacks == 0; });
}

bool PluginManager::HasPlugin(std::string_view routeKey) const
{
    return m_directory.FindRoute(std::string(routeKey)).has_value();
}

std::vector<std::string> PluginManager::ListPlugins() const
{
    std::vector<std::string> result;
    for (const auto& route : m_directory.ListAll()) {
        result.push_back(route.routeKey);
    }
    return result;
}

std::size_t PluginManager::PluginCount() const
{
    return m_directory.Count();
}

std::optional<std::string> PluginManager::FindRouteKeyByFunction(std::string_view function) const
{
    return m_directory.FindRouteKeyByFunction(std::string(function));
}

std::optional<std::string> PluginManager::FindRouteKeyByPluginId(std::int64_t pluginId) const
{
    return m_directory.ResolveModelRouteKey(pluginId);
}

std::vector<std::string> PluginManager::ListAlgorithms() const
{
    std::vector<std::string> result;
    for (const auto& route : m_directory.ListAll()) {
        result.insert(result.end(), route.functions.begin(), route.functions.end());
    }
    return result;
}

WorkerPluginProjection PluginManager::CaptureProjection()
{
    return m_snapshotBuilder.Build(m_directory.RefreshAndCaptureSnapshot());
}

std::optional<PluginRoute> PluginManager::SelectRoute(std::string_view routeKey)
{
    return m_directory.SelectByRouteKey(std::string(routeKey));
}

PluginInvocationResult PluginManager::Calculate(std::string_view routeKey, const std::string& payloadJson,
                                                dcp::plugin::v1::CalculateExecutionResponse* response)
{
    if (response == nullptr) {
        return {PluginInvocationStatus::kRejected, "Plugin 同步执行响应不能为空"};
    }
    const auto route = SelectRoute(routeKey);
    if (!route.has_value()) {
        return {PluginInvocationStatus::kRouteNotFound, "route_key 无可用 Plugin 实例"};
    }
    const PluginRpcResult rpcResult = m_client.CalculateExecution(*route, payloadJson, response);
    if (!rpcResult.succeeded) {
        m_directory.RecordHealthFailure(route->Snapshot(), m_failureThreshold);
        return {PluginInvocationStatus::kTransportFailure, rpcResult.errorMessage};
    }
    m_directory.RecordHealthSuccess(route->Snapshot());
    if (response->status().code() != dcp::v1::OPERATION_CODE_OK) {
        return {PluginInvocationStatus::kRejected, response->status().message()};
    }
    return {PluginInvocationStatus::kSucceeded, response->status().message()};
}

PluginRpcResult PluginManager::StartExecution(const PluginRoute& route, const std::string& jobId,
                                              const std::string& payloadJson,
                                              dcp::plugin::v1::StartExecutionResponse* response)
{
    const PluginRpcResult result = m_client.StartExecution(route, jobId, payloadJson, response);
    if (result.succeeded) {
        m_directory.RecordHealthSuccess(route.Snapshot());
    }
    return result;
}

PluginRpcResult PluginManager::GetExecution(const PluginRoute& route, const std::string& jobId,
                                            dcp::plugin::v1::GetExecutionResponse* response)
{
    const PluginRpcResult result = m_client.GetExecution(route, jobId, response);
    if (result.succeeded) {
        m_directory.RecordHealthSuccess(route.Snapshot());
    }
    return result;
}

bool PluginManager::Evict(std::string_view routeKey, std::string_view instanceId, const char* reason)
{
    const auto route = m_directory.FindInstance(std::string(instanceId));
    if (!route.has_value() || route->routeKey != routeKey) {
        return false;
    }
    const bool removed = m_directory.Evict(route->Snapshot(), PluginRemovalReason::kExecutionQueryFailed);
    if (removed) {
        WARNLOG("插件实例已驱逐: route_key=%s instance_id=%s reason=%s", route->routeKey.c_str(),
                route->instanceId.c_str(), reason);
    }
    return removed;
}

void PluginManager::HandlePluginRemoved(const PluginRemovedEvent& event)
{
    m_channelPool.Remove(event.route);
    DeletePlugin(event.route.instanceId);
    InstanceRemovedCallback callback;
    {
        std::lock_guard<bthread::Mutex> lock(m_callbackMutex);
        callback = m_instanceRemovedCallback;
        if (callback) {
            ++m_activeInstanceRemovedCallbacks;
        }
    }
    if (callback) {
        InvokeCallbackNoThrow("PluginManager.InstanceRemoved", callback, event);
        std::lock_guard<bthread::Mutex> lock(m_callbackMutex);
        --m_activeInstanceRemovedCallbacks;
        m_callbackCondition.notify_all();
    }
    m_registrationService.NotifyAlgorithmsChanged();
}

void PluginManager::SavePlugin(const PluginRoute& route)
{
    if (!m_runtimeStore) {
        return;
    }
    PluginMetadata metadata;
    metadata.instanceId = route.instanceId;
    metadata.routeKey = route.routeKey;
    metadata.pluginId = route.pluginId;
    metadata.rpcEndpoint = route.advertisedEndpoint;
    metadata.pluginVersion = route.pluginVersion;
    metadata.metadataDigest = route.metadataDigest;
    metadata.modelInfoJson = route.modelInfo;
    metadata.algorithms = route.functions;
    metadata.pluginType = route.pluginType;
    if (!m_runtimeStore->Upsert(metadata)) {
        WARNLOG("插件运行信息持久化降级，实时路由保持可用: instance_id=%s error=%s", route.instanceId.c_str(),
                m_runtimeStore->LastError().c_str());
    }
}

void PluginManager::DeletePlugin(const std::string& instanceId)
{
    if (m_runtimeStore && !m_runtimeStore->Remove(instanceId)) {
        WARNLOG("删除插件运行信息失败: instance_id=%s error=%s", instanceId.c_str(),
                m_runtimeStore->LastError().c_str());
    }
}

}  // namespace dcp
