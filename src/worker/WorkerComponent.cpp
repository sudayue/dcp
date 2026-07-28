/**
 * @file WorkerComponent.cpp
 * @brief Worker 组件实现
 */

#include "WorkerComponent.h"

#include <cerrno>
#include <memory>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <utility>

#include <brpc/controller.h>
#include <bthread/bthread.h>
#include <nlohmann/json.hpp>

#include "Log/Log.h"
#include "PluginManager/PluginRegService.h"
#include "Protocol/ProtocolValidation.h"
#include "plugins/PluginConstants.h"

namespace dcp {

namespace {
/// 健康探测周期等待粒度（每次最多睡 1s 后复查停止信号，兼顾停机响应与租约清理轮询）
constexpr int64_t kLeaseCleanupIntervalUs = 1000 * 1000LL;  // 1s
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
}  // namespace

WorkerComponent::WorkerComponent(std::size_t maxTasks, std::int64_t pluginLeaseTtlMs,
                                 std::int64_t healthProbeIntervalMs)
    : WorkerComponent(MakeWorkerComponentOptions(maxTasks, pluginLeaseTtlMs, healthProbeIntervalMs))
{
}

WorkerComponent::WorkerComponent(WorkerComponentOptions options)
    : m_pluginDirectory(std::make_unique<PluginRuntimeDirectory>(PluginRegistryOptions{}, options.pluginChannel)),
      m_regService(std::make_unique<PluginRegService>(m_pluginDirectory.get(), options.pluginLeaseTtlMs,
                                                      options.pluginHandshake)),
      m_executionCapacity(options.maxTasks),
      m_pluginLeaseTtlMs(options.pluginLeaseTtlMs > 0 ? options.pluginLeaseTtlMs : kDefaultPluginLeaseTtlMs),
      m_healthProbeIntervalMs(options.healthProbeIntervalMs > 0 ? options.healthProbeIntervalMs
                                                                : kDefaultWorkerHealthProbeIntervalMs),
      m_healthProbeRpcTimeoutMs(std::max(1, options.healthProbeRpcTimeoutMs)),
      m_maxConcurrentHealthProbes(std::max<std::size_t>(1, options.maxConcurrentHealthProbes))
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
    m_regService->CancelPendingHandshakes();
    m_executionCapacity.Close();
    StopTaskMonitor();
    StopHealthProbe();
    m_pluginDirectory->Clear();
}

// ========== 失效插件驱逐（层 2 / 层 3 共用） ==========

bool WorkerComponent::EvictPlugin(const PluginRoute& route, const char* reason)
{
    const bool removed = m_pluginDirectory->Evict(route.Identity(), PluginRemovalReason::kExecutionQueryFailed);
    if (removed) {
        WARNLOG("插件实例已驱逐: route_key=%s instance_id=%s reason=%s", route.routeKey.c_str(),
                route.instanceId.c_str(), reason);
    }
    return removed;
}

bool WorkerComponent::RecordPluginHealthFailure(const PluginRoute& route, const char* reason)
{
    const auto removedRoute = m_pluginDirectory->RecordHealthFailure(route.Identity(), kHealthFailureThreshold);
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
    if (!m_pluginDirectory->FindRoute(event.route.routeKey).has_value()) {
        DeletePlugin(event.route.routeKey);
    }
    INFOLOG("Plugin 实例已移除: route_key=%s instance_id=%s reason=%s", event.route.routeKey.c_str(),
            event.route.instanceId.c_str(), reason);
    m_regService->NotifyAlgorithmsChanged();
}

// ========== 健康探测（层 3） ==========

bool WorkerComponent::StartHealthProbe()
{
    bool expected = false;
    if (!m_healthProbeRunning.compare_exchange_strong(expected, true)) {
        return true;
    }
    if (bthread_start_background(&m_healthProbeBthread, nullptr, &WorkerComponent::HealthProbeRoutine, this) != 0) {
        m_healthProbeRunning.store(false);
        ERRLOG("启动健康探测 bthread 失败");
        return false;
    } else {
        m_healthProbeStarted = true;
    }
    return true;
}

void WorkerComponent::StopHealthProbe()
{
    {
        std::lock_guard<bthread::Mutex> lock(m_healthProbeWaitMutex);
        m_healthProbeRunning.store(false, std::memory_order_release);
    }
    m_healthProbeWaitCv.notify_all();

    if (m_healthProbeStarted) {
        bthread_join(m_healthProbeBthread, nullptr);
        m_healthProbeStarted = false;
    }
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
    const auto entry = m_pluginDirectory->GetOrCreateChannel(route);
    if (!entry || !entry->stub) {
        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_UNAVAILABLE);
        response->mutable_status()->set_message("无法连接 Plugin 实例");
        return WorkerExecutionFailureReason::kRejected;
    }

    dcp::plugin::v1::CalculateExecutionRequest pluginRequest;
    pluginRequest.set_route_key(target->routeKey);
    pluginRequest.set_instance_id(target->instanceId);
    pluginRequest.set_payload_json(request.payload_json());
    dcp::plugin::v1::CalculateExecutionResponse pluginResponse;
    brpc::Controller controller;
    entry->stub->CalculateExecution(&controller, &pluginRequest, &pluginResponse, nullptr);
    if (controller.Failed()) {
        RecordPluginHealthFailure(route, "同步执行传输失败");
        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_UNAVAILABLE);
        response->mutable_status()->set_message("Plugin 同步执行 RPC 失败: " + controller.ErrorText());
        return WorkerExecutionFailureReason::kRejected;
    }
    m_pluginDirectory->RecordHealthSuccess(route.Identity());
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

void* WorkerComponent::HealthProbeRoutine(void* arg)
{
    auto* self = static_cast<WorkerComponent*>(arg);
    int64_t nextHealthProbeUs = 0;
    while (self->m_healthProbeRunning.load(std::memory_order_acquire)) {
        self->m_pluginDirectory->RemoveExpired();

        if (nextHealthProbeUs <= 0) {
            self->ProbePluginsOnce(true);
            nextHealthProbeUs = self->m_healthProbeIntervalMs * 1000LL;
        }
        std::unique_lock<bthread::Mutex> waitLock(self->m_healthProbeWaitMutex);
        while (self->m_healthProbeRunning.load(std::memory_order_acquire)) {
            if (self->m_healthProbeWaitCv.wait_for(waitLock, kLeaseCleanupIntervalUs) == ETIMEDOUT) {
                break;
            }
        }
        if (!self->m_healthProbeRunning.load(std::memory_order_acquire)) {
            break;
        }
        waitLock.unlock();
        nextHealthProbeUs -= kLeaseCleanupIntervalUs;
    }
    return nullptr;
}

void* WorkerComponent::ProbePluginRoutine(void* arg)
{
    auto* context = static_cast<HealthProbeContext*>(arg);
    context->component->ProbePlugin(context->route);
    return nullptr;
}

void WorkerComponent::ProbePluginsOnce(bool stopAware)
{
    const std::vector<PluginRoute> routes = m_pluginDirectory->ListAll();
    for (std::size_t windowStart = 0; windowStart < routes.size(); windowStart += m_maxConcurrentHealthProbes) {
        if (stopAware && !m_healthProbeRunning.load(std::memory_order_acquire)) {
            break;
        }
        const std::size_t windowEnd = std::min(routes.size(), windowStart + m_maxConcurrentHealthProbes);
        std::vector<HealthProbeContext> contexts(windowEnd - windowStart);
        std::vector<bthread_t> bthreads(windowEnd - windowStart);
        std::vector<bool> started(windowEnd - windowStart, false);
        for (std::size_t index = windowStart; index < windowEnd; ++index) {
            const std::size_t contextIndex = index - windowStart;
            contexts[contextIndex] = {this, routes[index]};
            if (bthread_start_background(&bthreads[contextIndex], nullptr, &WorkerComponent::ProbePluginRoutine,
                                         &contexts[contextIndex]) == 0) {
                started[contextIndex] = true;
            } else {
                ProbePlugin(routes[index]);
            }
        }
        for (std::size_t index = 0; index < started.size(); ++index) {
            if (started[index]) {
                bthread_join(bthreads[index], nullptr);
            }
        }
    }
}

void WorkerComponent::ProbePlugin(const PluginRoute& route)
{
    auto entry = m_pluginDirectory->GetOrCreateChannel(route);
    if (!entry || !entry->stub) {
        RecordPluginHealthFailure(route, "无法建立反向通道");
        return;
    }
    dcp::plugin::v1::PluginHealthCheckRequest request;
    dcp::plugin::v1::PluginHealthCheckResponse response;
    brpc::Controller controller;
    controller.set_timeout_ms(m_healthProbeRpcTimeoutMs);
    entry->stub->HealthCheck(&controller, &request, &response, nullptr);
    if (controller.Failed() || response.status().code() != dcp::v1::OPERATION_CODE_OK) {
        RecordPluginHealthFailure(route, controller.Failed() ? "健康检查 RPC 失败" : "健康检查未通过");
        return;
    }
    m_pluginDirectory->RecordHealthSuccess(route.Identity());
}

// ========== 插件管理服务访问 ==========

PluginRegService* WorkerComponent::GetRegService()
{
    return m_regService.get();
}

// ========== SQLite 插件元数据 ==========

bool WorkerComponent::InitDatabase(const std::string& databasePath)
{
    auto metadataStore = std::make_unique<PluginMetadataStore>();
    if (!metadataStore->Open(databasePath)) {
        ERRLOG("插件元数据数据库初始化失败: path=%s error=%s", databasePath.c_str(),
               metadataStore->LastError().c_str());
        return false;
    }
    m_metadataStore = std::move(metadataStore);
    return true;
}

void WorkerComponent::SavePlugin(const std::string& routeKey, int port, const std::string& version,
                                 std::int64_t pluginId, const std::string& modelInfoJson,
                                 const std::vector<std::string>& algorithms, const std::string& type)
{
    if (!m_metadataStore)
        return;
    PluginMetadata metadata;
    metadata.routeKey = routeKey;
    metadata.port = port;
    metadata.pluginVersion = version;
    metadata.pluginId = pluginId;
    metadata.modelInfoJson = modelInfoJson;
    metadata.algorithms = algorithms;
    metadata.pluginType = type;
    if (!m_metadataStore->Upsert(metadata)) {
        WARNLOG("插件元数据持久化降级，实时路由保持可用: route_key=%s error=%s", routeKey.c_str(),
                m_metadataStore->LastError().c_str());
    }
}

void WorkerComponent::DeletePlugin(const std::string& routeKey)
{
    if (m_metadataStore && !m_metadataStore->Remove(routeKey)) {
        WARNLOG("删除插件元数据失败: route_key=%s error=%s", routeKey.c_str(), m_metadataStore->LastError().c_str());
    }
}

std::vector<dcp::v1::PluginDescriptor> WorkerComponent::GetPluginsInfo() const
{
    auto livePlugins = ListLivePluginInfos();
    if (!m_metadataStore) {
        return livePlugins;
    }

    std::unordered_map<std::string, PluginMetadata> metadataByRouteKey;
    for (auto& metadata : m_metadataStore->List()) {
        metadataByRouteKey.emplace(metadata.routeKey, std::move(metadata));
    }
    for (auto& plugin : livePlugins) {
        const auto metadataIterator = metadataByRouteKey.find(plugin.route_key());
        if (metadataIterator == metadataByRouteKey.end()) {
            continue;
        }
        const PluginMetadata& metadata = metadataIterator->second;
        plugin.set_port(metadata.port);
        plugin.set_plugin_version(metadata.pluginVersion);
        plugin.set_plugin_id(metadata.pluginId);
        plugin.set_model_info(metadata.modelInfoJson);
        plugin.set_plugin_type(metadata.pluginType);
        plugin.clear_algorithms();
        for (const auto& algorithm : metadata.algorithms) {
            plugin.add_algorithms(algorithm);
        }
    }
    return livePlugins;
}

std::vector<dcp::v1::PluginDescriptor> WorkerComponent::ListLivePluginInfos() const
{
    return CapturePluginProjection().plugins;
}

std::vector<std::string> WorkerComponent::ListSupportedRouteKeys() const
{
    return CapturePluginProjection().supportedRouteKeys;
}

WorkerPluginProjection WorkerComponent::CapturePluginProjection() const
{
    const PluginDirectorySnapshot directorySnapshot = m_pluginDirectory->CaptureSnapshot();
    WorkerPluginProjection projection;
    projection.sourceGeneration = directorySnapshot.sourceGeneration;
    projection.plugins.reserve(directorySnapshot.routes.size());
    projection.supportedRouteKeys.reserve(directorySnapshot.routes.size());
    for (const auto& route : directorySnapshot.routes) {
        projection.supportedRouteKeys.push_back(route.routeKey);
        if (route.pluginType.empty()) {
            continue;
        }
        dcp::v1::PluginDescriptor plugin;
        plugin.set_route_key(route.routeKey);
        plugin.set_plugin_version(route.pluginVersion);
        plugin.set_plugin_id(route.pluginId);
        plugin.set_model_info(route.modelInfo);
        plugin.set_port(route.port);
        plugin.set_instance_id(route.instanceId);
        plugin.set_advertised_endpoint(route.advertisedEndpoint);
        plugin.set_metadata_digest(route.metadataDigest);
        plugin.set_plugin_type(route.pluginType);
        for (const auto& function : route.functions) {
            plugin.add_algorithms(function);
        }
        projection.plugins.push_back(std::move(plugin));
    }
    std::sort(projection.supportedRouteKeys.begin(), projection.supportedRouteKeys.end());
    projection.supportedRouteKeys.erase(
        std::unique(projection.supportedRouteKeys.begin(), projection.supportedRouteKeys.end()),
        projection.supportedRouteKeys.end());
    return projection;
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
    const auto channelEntry = m_pluginDirectory->GetOrCreateChannel(ToPluginRoute(target));
    if (!channelEntry || !channelEntry->stub) {
        return {ExecutionStartDispatchStatus::kRejected, "无法连接 Plugin 实例"};
    }
    dcp::plugin::v1::StartExecutionRequest request;
    request.set_job_id(jobId);
    request.set_route_key(target.routeKey);
    request.set_instance_id(target.instanceId);
    request.set_payload_json(payloadJson);
    dcp::plugin::v1::StartExecutionResponse response;
    brpc::Controller controller;
    channelEntry->stub->StartExecution(&controller, &request, &response, nullptr);
    if (controller.Failed()) {
        return {ExecutionStartDispatchStatus::kUncertain, controller.ErrorText()};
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
    const auto channelEntry = m_pluginDirectory->GetOrCreateChannel(ToPluginRoute(target));
    if (!channelEntry || !channelEntry->stub) {
        return result;
    }
    dcp::plugin::v1::GetExecutionRequest request;
    request.set_job_id(jobId);
    request.set_route_key(target.routeKey);
    request.set_instance_id(target.instanceId);
    dcp::plugin::v1::GetExecutionResponse response;
    brpc::Controller controller;
    channelEntry->stub->GetExecution(&controller, &request, &response, nullptr);
    if (controller.Failed()) {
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
        m_pluginDirectory->RecordHealthSuccess(currentRoute->Identity());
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
