/**
 * @file WorkerComponent.cpp
 * @brief Worker 组件实现
 */

#include "WorkerComponent.h"

#include <memory>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <utility>

#include <nlohmann/json.hpp>

#include "Log/Log.h"
#include "Plugin/Registration/PluginRegistrationService.h"
#include "Protocol/ProtocolValidation.h"
#include "plugins/PluginConstants.h"

namespace dcp {

namespace {
constexpr std::uint32_t kHealthFailureThreshold = 2;

WorkerComponentOptions MakeWorkerComponentOptions(std::size_t maxTasks, std::int64_t pluginLeaseTtlMs,
                                                  std::int64_t healthProbeIntervalMs)
{
    WorkerComponentOptions options;
    options.maxTasks = maxTasks;
    options.pluginLeaseTtlMs = pluginLeaseTtlMs;
    options.healthProbeIntervalMs = healthProbeIntervalMs;
    return options;
}

PluginHealthMonitorOptions MakePluginHealthMonitorOptions(const WorkerComponentOptions& options)
{
    PluginHealthMonitorOptions healthOptions;
    healthOptions.probeInterval = options.healthProbeIntervalMs > 0
                                      ? std::chrono::milliseconds(options.healthProbeIntervalMs)
                                      : std::chrono::milliseconds(kDefaultWorkerHealthProbeIntervalMs);
    healthOptions.rpcTimeout = std::chrono::milliseconds(std::max<std::int64_t>(1, options.healthProbeRpcTimeoutMs));
    healthOptions.maxConcurrency = options.maxConcurrentHealthProbes;
    healthOptions.failureThreshold = kHealthFailureThreshold;
    return healthOptions;
}
}  // namespace

WorkerComponent::WorkerComponent(std::size_t maxTasks, std::int64_t pluginLeaseTtlMs,
                                 std::int64_t healthProbeIntervalMs)
    : WorkerComponent(MakeWorkerComponentOptions(maxTasks, pluginLeaseTtlMs, healthProbeIntervalMs))
{
}

WorkerComponent::WorkerComponent(WorkerComponentOptions options)
    : m_pluginDirectory(std::make_unique<PluginDirectory>()),
      m_pluginChannelPool(options.pluginChannel),
      m_pluginClient(m_pluginChannelPool),
      m_pluginHealthMonitor(*m_pluginDirectory, m_pluginClient, MakePluginHealthMonitorOptions(options)),
      m_registrationService(std::make_unique<PluginRegistrationService>(
          m_pluginDirectory.get(), m_pluginClient, options.pluginLeaseTtlMs, options.pluginHandshake)),
      m_executionCapacity(options.maxTasks),
      m_pluginLeaseTtlMs(options.pluginLeaseTtlMs > 0 ? options.pluginLeaseTtlMs : kDefaultPluginLeaseTtlMs)
{
    m_taskCoordinator = std::make_unique<TaskCoordinator>(
        std::move(options.taskCoordinator), m_executionCapacity,
        [this](const std::string& routeKey) { return SelectExecutionTarget(routeKey); },
        [this](const PluginExecutionTarget& target, const std::string& jobId, const std::string& payloadJson) {
            return DispatchStartExecution(target, jobId, payloadJson);
        },
        [this](const PluginExecutionTarget& target, const std::string& jobId) {
            return DispatchGetExecution(target, jobId);
        });
    m_taskCoordinator->SetInstanceUnhealthyCallback([this](const PluginExecutionTarget& target) {
        const auto route = m_pluginDirectory->FindInstance(target.instanceId);
        if (route.has_value()) {
            EvictPlugin(*route, "异步执行查询连续失败");
        }
    });
    m_pluginDirectory->SetRemovedCallback([this](const PluginRemovedEvent& event) { HandlePluginRemoved(event); });
}

WorkerComponent::~WorkerComponent()
{
    // 兜底：确保健康探测 bthread 在成员析构前退出，避免 UAF
    StopHealthProbe();
}

// ========== 查询 ==========

bool WorkerComponent::HasPlugin(const std::string& routeKey) const
{
    return m_pluginDirectory->FindRoute(routeKey).has_value();
}

std::vector<std::string> WorkerComponent::ListPlugins() const
{
    std::vector<std::string> result;
    for (const auto& route : m_pluginDirectory->ListAll()) {
        result.push_back(route.routeKey);
    }
    return result;
}

size_t WorkerComponent::GetPluginCount() const
{
    return m_pluginDirectory->Count();
}

std::optional<std::string> WorkerComponent::FindRouteKeyByFunction(const std::string& function) const
{
    return m_pluginDirectory->FindRouteKeyByFunction(function);
}

std::optional<std::string> WorkerComponent::FindRouteKeyByPluginId(std::int64_t pluginId) const
{
    return m_pluginDirectory->ResolveModelRouteKey(pluginId);
}

std::vector<std::string> WorkerComponent::ListAlgorithms() const
{
    std::vector<std::string> result;
    for (const auto& route : m_pluginDirectory->ListAll()) {
        result.insert(result.end(), route.functions.begin(), route.functions.end());
    }
    return result;
}

void WorkerComponent::StopAll()
{
    m_executionCapacity.Close();
    StopTaskMonitor();
    StopHealthProbe();
    m_pluginDirectory->Clear();
    m_pluginChannelPool.Clear();
}

// ========== 失效插件驱逐（层 2 / 层 3 共用） ==========

bool WorkerComponent::EvictPlugin(const PluginRoute& route, const char* reason)
{
    const bool removed = m_pluginDirectory->Evict(route.Snapshot(), PluginRemovalReason::kExecutionQueryFailed);
    if (removed) {
        WARNLOG("插件实例已驱逐: route_key=%s instance_id=%s reason=%s", route.routeKey.c_str(),
                route.instanceId.c_str(), reason);
    }
    return removed;
}

bool WorkerComponent::RecordPluginHealthFailure(const PluginRoute& route, const char* reason)
{
    const auto removedRoute = m_pluginDirectory->RecordHealthFailure(route.Snapshot(), kHealthFailureThreshold);
    if (!removedRoute.has_value()) {
        WARNLOG("Plugin 健康探测失败，等待再次确认: route_key=%s instance_id=%s reason=%s", route.routeKey.c_str(),
                route.instanceId.c_str(), reason);
        return false;
    }
    WARNLOG("Plugin 连续健康探测失败，实例已驱逐: route_key=%s instance_id=%s reason=%s",
            removedRoute->routeKey.c_str(), removedRoute->instanceId.c_str(), reason);
    return true;
}

void WorkerComponent::HandlePluginRemoved(const PluginRemovedEvent& event)
{
    const char* taskErrorMessage = "Plugin 实例已失效";
    const char* reason = "实例失效";
    switch (event.reason) {
        case PluginRemovalReason::kExplicitUnregister:
            taskErrorMessage = "Plugin 实例已注销";
            reason = "主动注销";
            break;
        case PluginRemovalReason::kLeaseExpired:
            taskErrorMessage = "Plugin 租约已过期";
            reason = "租约过期";
            break;
        case PluginRemovalReason::kHealthCheckFailed:
            taskErrorMessage = "Plugin 实例健康检查失败";
            reason = "健康检查失败";
            break;
        case PluginRemovalReason::kExecutionQueryFailed:
            taskErrorMessage = "Plugin 实例已失效";
            reason = "执行查询失败";
            break;
    }
    m_taskCoordinator->FailBindingsForInstance(event.route.instanceId, taskErrorMessage);
    m_pluginChannelPool.Remove(event.route);
    DeletePlugin(event.route.instanceId);
    INFOLOG("Plugin 实例已移除: route_key=%s instance_id=%s reason=%s", event.route.routeKey.c_str(),
            event.route.instanceId.c_str(), reason);
    m_registrationService->NotifyAlgorithmsChanged();
}

// ========== 健康探测（层 3） ==========

bool WorkerComponent::StartHealthProbe()
{
    return m_pluginHealthMonitor.Start();
}

void WorkerComponent::StopHealthProbe()
{
    m_pluginHealthMonitor.Stop();
}

bool WorkerComponent::StartTaskMonitor()
{
    return m_taskCoordinator->Start();
}

void WorkerComponent::StopTaskMonitor()
{
    m_taskCoordinator->Stop();
}

WorkerExecutionFailureReason WorkerComponent::StartTask(const dcp::v1::StartTaskRequest& request,
                                                        dcp::v1::StartTaskResponse* response)
{
    return m_taskCoordinator->StartTask(request, response);
}

WorkerExecutionFailureReason WorkerComponent::GetTask(const dcp::v1::GetTaskRequest& request,
                                                      dcp::v1::GetTaskResponse* response)
{
    m_taskCoordinator->GetTask(request, response);
    return response->status().code() == dcp::v1::OPERATION_CODE_OK ? WorkerExecutionFailureReason::kNone
                                                                   : WorkerExecutionFailureReason::kRejected;
}

WorkerExecutionFailureReason WorkerComponent::CalculateTask(const dcp::v1::CalculateTaskRequest& request,
                                                            dcp::v1::CalculateTaskResponse* response)
{
    const nlohmann::json payload = nlohmann::json::parse(request.payload_json(), nullptr, false);
    if (!IsValidRouteKey(request.route_key()) || payload.is_discarded() || !payload.is_object()) {
        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_INVALID_ARGUMENT);
        response->mutable_status()->set_message("route_key 或 JSON payload 无效");
        return WorkerExecutionFailureReason::kRejected;
    }
    std::optional<ExecutionPermit> permit = m_executionCapacity.TryAcquire();
    if (!permit.has_value()) {
        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_UNAVAILABLE);
        response->mutable_status()->set_message("Worker 任务容量已满");
        return WorkerExecutionFailureReason::kCapacityExhausted;
    }
    const auto target = SelectExecutionTarget(request.route_key());
    if (!target.has_value()) {
        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_NOT_FOUND);
        response->mutable_status()->set_message("route_key 无可用 Plugin 实例");
        return WorkerExecutionFailureReason::kRejected;
    }
    const PluginRoute route = ToPluginRoute(*target);
    dcp::plugin::v1::CalculateExecutionResponse pluginResponse;
    const PluginRpcResult rpcResult = m_pluginClient.CalculateExecution(route, request.payload_json(), &pluginResponse);
    if (!rpcResult.succeeded) {
        RecordPluginHealthFailure(route, "同步执行传输失败");
        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_UNAVAILABLE);
        response->mutable_status()->set_message("Plugin 同步执行 RPC 失败: " + rpcResult.errorMessage);
        return WorkerExecutionFailureReason::kRejected;
    }
    m_pluginDirectory->RecordHealthSuccess(route.Snapshot());
    response->mutable_status()->CopyFrom(pluginResponse.status());
    response->mutable_result()->CopyFrom(pluginResponse.result());
    return pluginResponse.status().code() == dcp::v1::OPERATION_CODE_OK ? WorkerExecutionFailureReason::kNone
                                                                        : WorkerExecutionFailureReason::kRejected;
}

std::size_t WorkerComponent::ActiveTaskCount() const
{
    return m_executionCapacity.Capture().activeTasks;
}

std::size_t WorkerComponent::MaxTaskCount() const
{
    return m_executionCapacity.Capture().maxTasks;
}

LoadSnapshot WorkerComponent::CaptureLoadSnapshot() const
{
    return m_executionCapacity.Capture();
}

void WorkerComponent::SetTaskEventCallback(TaskCoordinator::EventCallback callback)
{
    m_taskCoordinator->SetEventCallback(std::move(callback));
}

void WorkerComponent::SetTaskLoadChangedCallback(std::function<void()> callback)
{
    if (!callback) {
        m_executionCapacity.SetChangedCallback({});
        return;
    }
    m_executionCapacity.SetChangedCallback(
        [callback = std::move(callback)](const LoadSnapshot& /*snapshot*/) { callback(); });
}

// ========== 插件管理服务访问 ==========

PluginRegistrationService* WorkerComponent::GetRegistrationService()
{
    return m_registrationService.get();
}

// ========== SQLite 插件元数据 ==========

bool WorkerComponent::InitDatabase(const std::string& databasePath)
{
    auto metadataStore = std::make_unique<PluginRuntimeStore>();
    if (!metadataStore->Open(databasePath)) {
        ERRLOG("插件元数据数据库初始化失败: path=%s error=%s", databasePath.c_str(),
               metadataStore->LastError().c_str());
        return false;
    }
    m_metadataStore = std::move(metadataStore);
    return true;
}

void WorkerComponent::SavePlugin(const PluginRoute& route)
{
    if (!m_metadataStore) {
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
    if (!m_metadataStore->Upsert(metadata)) {
        WARNLOG("插件运行信息持久化降级，实时路由保持可用: instance_id=%s error=%s", route.instanceId.c_str(),
                m_metadataStore->LastError().c_str());
    }
}

void WorkerComponent::DeletePlugin(const std::string& instanceId)
{
    if (m_metadataStore && !m_metadataStore->Remove(instanceId)) {
        WARNLOG("删除插件运行信息失败: instance_id=%s error=%s", instanceId.c_str(),
                m_metadataStore->LastError().c_str());
    }
}

std::vector<dcp::v1::PluginInstanceSnapshot> WorkerComponent::GetPluginsInfo()
{
    return ListLivePluginInfos();
}

std::vector<dcp::v1::PluginInstanceSnapshot> WorkerComponent::ListLivePluginInfos()
{
    return CapturePluginProjection().plugins;
}

std::vector<std::string> WorkerComponent::ListSupportedRouteKeys()
{
    return CapturePluginProjection().supportedRouteKeys;
}

WorkerPluginProjection WorkerComponent::CapturePluginProjection()
{
    return m_pluginSnapshotBuilder.Build(m_pluginDirectory->RefreshAndCaptureSnapshot());
}

std::optional<PluginExecutionTarget> WorkerComponent::SelectExecutionTarget(const std::string& routeKey)
{
    const auto route = m_pluginDirectory->SelectByRouteKey(routeKey);
    if (!route.has_value()) {
        return std::nullopt;
    }
    return PluginExecutionTarget{route->routeKey, route->instanceId, route->advertisedEndpoint};
}

ExecutionStartDispatchResult WorkerComponent::DispatchStartExecution(const PluginExecutionTarget& target,
                                                                     const std::string& jobId,
                                                                     const std::string& payloadJson)
{
    dcp::plugin::v1::StartExecutionResponse response;
    const PluginRpcResult rpcResult =
        m_pluginClient.StartExecution(ToPluginRoute(target), jobId, payloadJson, &response);
    if (!rpcResult.succeeded) {
        return {ExecutionStartDispatchStatus::kUncertain, rpcResult.errorMessage};
    }
    RecordPluginRpcSuccess(target);
    if (response.status().code() != dcp::v1::OPERATION_CODE_OK) {
        return {ExecutionStartDispatchStatus::kRejected, response.status().message()};
    }
    return {ExecutionStartDispatchStatus::kAccepted, response.status().message()};
}

ExecutionQueryResult WorkerComponent::DispatchGetExecution(const PluginExecutionTarget& target,
                                                           const std::string& jobId)
{
    ExecutionQueryResult result;
    dcp::plugin::v1::GetExecutionResponse response;
    const PluginRpcResult rpcResult = m_pluginClient.GetExecution(ToPluginRoute(target), jobId, &response);
    if (!rpcResult.succeeded) {
        return result;
    }
    RecordPluginRpcSuccess(target);
    if (response.status().code() == dcp::v1::OPERATION_CODE_NOT_FOUND) {
        result.status = ExecutionQueryStatus::kNotFound;
        return result;
    }
    if (response.status().code() != dcp::v1::OPERATION_CODE_OK) {
        return result;
    }
    result.status = ExecutionQueryStatus::kFound;
    result.state = response.state();
    result.progressPercent = response.progress_percent();
    result.result.CopyFrom(response.result());
    if (response.state() == dcp::plugin::v1::EXECUTION_STATE_FAILED) {
        result.errorMessage = response.status().message();
    }
    return result;
}

void WorkerComponent::RecordPluginRpcSuccess(const PluginExecutionTarget& target)
{
    const auto currentRoute = m_pluginDirectory->FindInstance(target.instanceId);
    if (currentRoute.has_value() && currentRoute->routeKey == target.routeKey) {
        m_pluginDirectory->RecordHealthSuccess(currentRoute->Snapshot());
    }
}

PluginRoute WorkerComponent::ToPluginRoute(const PluginExecutionTarget& target)
{
    PluginRoute route;
    route.routeKey = target.routeKey;
    route.instanceId = target.instanceId;
    route.advertisedEndpoint = target.rpcEndpoint;
    return route;
}

}  // namespace dcp
