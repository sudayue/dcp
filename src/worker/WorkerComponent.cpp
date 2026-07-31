/**
 * @file WorkerComponent.cpp
 * @brief Worker 组件实现
 */

#include "WorkerComponent.h"

#include <algorithm>
#include <optional>
#include <utility>

#include <nlohmann/json.hpp>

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

PluginManagerOptions MakePluginManagerOptions(const WorkerComponentOptions& options)
{
    PluginManagerOptions managerOptions;
    managerOptions.channel = options.pluginChannel;
    managerOptions.health = MakePluginHealthMonitorOptions(options);
    managerOptions.leaseTtlMs = options.pluginLeaseTtlMs > 0 ? options.pluginLeaseTtlMs : kDefaultPluginLeaseTtlMs;
    managerOptions.handshake = options.pluginHandshake;
    return managerOptions;
}
}  // namespace

WorkerComponent::WorkerComponent(std::size_t maxTasks, std::int64_t pluginLeaseTtlMs,
                                 std::int64_t healthProbeIntervalMs)
    : WorkerComponent(MakeWorkerComponentOptions(maxTasks, pluginLeaseTtlMs, healthProbeIntervalMs))
{
}

WorkerComponent::WorkerComponent(WorkerComponentOptions options)
    : m_pluginManager(MakePluginManagerOptions(options)), m_executionCapacity(options.maxTasks)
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
        m_pluginManager.Evict(target.routeKey, target.instanceId, "异步执行查询连续失败");
    });
    m_pluginManager.SetInstanceRemovedCallback([this](const PluginRemovedEvent& event) { HandlePluginRemoved(event); });
}

WorkerComponent::~WorkerComponent()
{
    // 兜底：确保健康探测 bthread 在成员析构前退出，避免 UAF
    StopHealthProbe();
}

// ========== 查询 ==========

bool WorkerComponent::HasPlugin(const std::string& routeKey) const
{
    return m_pluginManager.HasPlugin(routeKey);
}

std::vector<std::string> WorkerComponent::ListPlugins() const
{
    return m_pluginManager.ListPlugins();
}

size_t WorkerComponent::GetPluginCount() const
{
    return m_pluginManager.PluginCount();
}

std::optional<std::string> WorkerComponent::FindRouteKeyByFunction(const std::string& function) const
{
    return m_pluginManager.FindRouteKeyByFunction(function);
}

std::optional<std::string> WorkerComponent::FindRouteKeyByPluginId(std::int64_t pluginId) const
{
    return m_pluginManager.FindRouteKeyByPluginId(pluginId);
}

std::vector<std::string> WorkerComponent::ListAlgorithms() const
{
    return m_pluginManager.ListAlgorithms();
}

void WorkerComponent::StopAll()
{
    m_executionCapacity.Close();
    StopTaskMonitor();
    m_pluginManager.Stop();
}

void WorkerComponent::HandlePluginRemoved(const PluginRemovedEvent& event)
{
    const char* taskErrorMessage = "Plugin 实例已失效";
    switch (event.reason) {
        case PluginRemovalReason::kExplicitUnregister:
            taskErrorMessage = "Plugin 实例已注销";
            break;
        case PluginRemovalReason::kLeaseExpired:
            taskErrorMessage = "Plugin 租约已过期";
            break;
        case PluginRemovalReason::kHealthCheckFailed:
            taskErrorMessage = "Plugin 实例健康检查失败";
            break;
        case PluginRemovalReason::kExecutionQueryFailed:
            taskErrorMessage = "Plugin 实例已失效";
            break;
    }
    m_taskCoordinator->FailBindingsForInstance(event.route.instanceId, taskErrorMessage);
}

// ========== 健康探测（层 3） ==========

bool WorkerComponent::StartHealthProbe()
{
    return m_pluginManager.Start();
}

void WorkerComponent::StopHealthProbe()
{
    m_pluginManager.StopMonitoring();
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
    dcp::plugin::v1::CalculateExecutionResponse pluginResponse;
    const PluginInvocationResult result =
        m_pluginManager.Calculate(request.route_key(), request.payload_json(), &pluginResponse);
    switch (result.status) {
        case PluginInvocationStatus::kRouteNotFound:
            response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_NOT_FOUND);
            response->mutable_status()->set_message(result.message);
            return WorkerExecutionFailureReason::kRejected;
        case PluginInvocationStatus::kTransportFailure:
            response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_UNAVAILABLE);
            response->mutable_status()->set_message("Plugin 同步执行 RPC 失败: " + result.message);
            return WorkerExecutionFailureReason::kRejected;
        case PluginInvocationStatus::kRejected:
        case PluginInvocationStatus::kSucceeded:
            break;
    }
    response->mutable_status()->CopyFrom(pluginResponse.status());
    response->mutable_result()->CopyFrom(pluginResponse.result());
    return result.status == PluginInvocationStatus::kSucceeded ? WorkerExecutionFailureReason::kNone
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
    return &m_pluginManager.RegistrationService();
}

// ========== SQLite 插件元数据 ==========

bool WorkerComponent::InitDatabase(const std::string& databasePath)
{
    return m_pluginManager.OpenRuntimeStore(databasePath);
}

void WorkerComponent::SetPluginAlgorithmsChangedCallback(std::function<void()> callback)
{
    m_pluginManager.SetAlgorithmsChangedCallback(std::move(callback));
}

void WorkerComponent::SetAllowedPluginEndpointHosts(std::vector<std::string> allowedHosts)
{
    m_pluginManager.SetAllowedEndpointHosts(std::move(allowedHosts));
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
    return m_pluginManager.CaptureProjection();
}

std::optional<PluginExecutionTarget> WorkerComponent::SelectExecutionTarget(const std::string& routeKey)
{
    const auto route = m_pluginManager.SelectRoute(routeKey);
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
        m_pluginManager.StartExecution(ToPluginRoute(target), jobId, payloadJson, &response);
    if (!rpcResult.succeeded) {
        return {ExecutionStartDispatchStatus::kUncertain, rpcResult.errorMessage};
    }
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
    const PluginRpcResult rpcResult = m_pluginManager.GetExecution(ToPluginRoute(target), jobId, &response);
    if (!rpcResult.succeeded) {
        return result;
    }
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

PluginRoute WorkerComponent::ToPluginRoute(const PluginExecutionTarget& target)
{
    PluginRoute route;
    route.routeKey = target.routeKey;
    route.instanceId = target.instanceId;
    route.advertisedEndpoint = target.rpcEndpoint;
    return route;
}

}  // namespace dcp
