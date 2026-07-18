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

#include "Base/Uuid.h"
#include "Log/Log.h"
#include "PluginManager/PluginRegService.h"
#include "Protocol/ProtocolValidation.h"
#include "plugins/PluginConstants.h"

namespace dcp {

namespace {
/// 健康探测周期（层 3）
constexpr int64_t kHealthProbeIntervalUs = 30 * 1000 * 1000LL;  // 30s
constexpr int64_t kLeaseCleanupIntervalUs = 1000 * 1000LL;      // 1s
/// 健康探测 RPC 超时
constexpr int kHealthCheckRpcTimeoutMs = 1000;
constexpr std::uint32_t kHealthFailureThreshold = 2;
constexpr char kBrpcProtocol[] = "baidu_std";
}  // namespace

WorkerComponent::WorkerComponent(std::size_t maxTasks)
    : m_registry(std::make_unique<PluginRegistry>()), m_regService(std::make_unique<PluginRegService>(m_registry.get()))
{
    TaskCoordinatorOptions options;
    options.maxTasks = maxTasks;
    m_taskCoordinator = std::make_unique<TaskCoordinator>(
        options, [this](const std::string& routeKey) { return SelectExecutionTarget(routeKey); },
        [this](const PluginExecutionTarget& target, const std::string& jobId, const std::string& payloadJson) {
            return DispatchStartExecution(target, jobId, payloadJson);
        },
        [this](const PluginExecutionTarget& target, const std::string& jobId) {
            return DispatchGetExecution(target, jobId);
        });
    m_taskCoordinator->SetInstanceUnhealthyCallback([this](const PluginExecutionTarget& target) {
        const auto route = m_registry->FindInstance(target.instanceId);
        if (route.has_value()) {
            EvictPlugin(*route, "execution query failure");
        }
    });
}

WorkerComponent::~WorkerComponent()
{
    // 兜底：确保健康探测 bthread 在成员析构前退出，避免 UAF
    StopHealthProbe();
}

// ========== 查询 ==========

bool WorkerComponent::HasPlugin(const std::string& pluginId) const
{
    return m_registry->FindRoute(pluginId).has_value();
}

std::vector<std::string> WorkerComponent::ListPlugins() const
{
    std::vector<std::string> result;
    for (const auto& route : m_registry->ListAll()) {
        result.push_back(route.pluginId);
    }
    return result;
}

size_t WorkerComponent::GetPluginCount() const
{
    return m_registry->Count();
}

std::optional<std::string> WorkerComponent::FindPluginByFunction(const std::string& function) const
{
    return m_registry->FindPluginByFunction(function);
}

std::optional<std::string> WorkerComponent::FindPluginIdById(int id) const
{
    return m_registry->ResolveModelPluginId(id);
}

// ========== PluginRuntime 接口 ==========

bool WorkerComponent::Execute(const dcp::plugin::v1::PluginExecuteRequest* request,
                              dcp::plugin::v1::PluginExecuteResponse* response)
{
    if (!request) {
        ERRLOG("null request");
        return false;
    }
    if (!response) {
        ERRLOG("null response");
        return false;
    }

    std::string pluginId;
    switch (request->route_target_case()) {
        case dcp::plugin::v1::PluginExecuteRequest::kId: {
            auto foundPluginId = FindPluginIdById(request->id());
            if (!foundPluginId.has_value()) {
                response->set_code(kPluginErrorUnknownAlgorithm);
                response->set_message("未找到 catalog id 对应的插件: " + std::to_string(request->id()));
                return false;
            }
            pluginId = *foundPluginId;
            break;
        }
        case dcp::plugin::v1::PluginExecuteRequest::kPluginId:
            if (request->plugin_id().empty() || !HasPlugin(request->plugin_id())) {
                response->set_code(kPluginErrorUnknownAlgorithm);
                response->set_message("未找到 plugin_id 对应的插件: " + request->plugin_id());
                return false;
            }
            pluginId = request->plugin_id();
            break;
        case dcp::plugin::v1::PluginExecuteRequest::ROUTE_TARGET_NOT_SET:
            response->set_code(kPluginErrorMissingParam);
            response->set_message("缺少插件路由目标");
            return false;
    }

    return ExecuteByPluginId(pluginId, *request, response);
}

std::vector<std::string> WorkerComponent::ListAlgorithms() const
{
    std::vector<std::string> result;
    for (const auto& route : m_registry->ListAll()) {
        result.insert(result.end(), route.functions.begin(), route.functions.end());
    }
    return result;
}

void WorkerComponent::StopAll()
{
    StopTaskMonitor();
    StopHealthProbe();
    m_registry->Clear();
    std::lock_guard<bthread::Mutex> lock(m_channelMutex);
    m_channels.clear();
}

// ========== 失效插件驱逐（层 2 / 层 3 共用） ==========

bool WorkerComponent::EvictPlugin(const PluginRoute& route, const char* reason)
{
    const bool removed = m_registry->CompareAndEvict(route.Identity());
    RemoveChannel(route);
    if (removed) {
        m_taskCoordinator->FailBindingsForInstance(route.instanceId, "Plugin 实例已失效");
        if (!m_registry->FindRoute(route.pluginId).has_value()) {
            DeletePlugin(route.pluginId);
        }
        WARNLOG("插件实例已驱逐: plugin_id=%s instance_id=%s reason=%s", route.pluginId.c_str(),
                route.instanceId.c_str(), reason);
        // 通知 WorkerApp 算法列表变更，上报 Master 从 ListAlgorithms 移除
        if (m_regService) {
            m_regService->NotifyAlgorithmsChanged();
        }
    }
    return removed;
}

bool WorkerComponent::RecordPluginHealthFailure(const PluginRoute& route, const char* reason)
{
    const auto removedRoute = m_registry->RecordHealthFailure(route.Identity(), kHealthFailureThreshold);
    if (!removedRoute.has_value()) {
        WARNLOG("Plugin 健康探测失败，等待再次确认: plugin_id=%s instance_id=%s reason=%s", route.pluginId.c_str(),
                route.instanceId.c_str(), reason);
        return false;
    }
    RemoveChannel(*removedRoute);
    m_taskCoordinator->FailBindingsForInstance(removedRoute->instanceId, "Plugin 实例健康检查失败");
    if (!m_registry->FindRoute(removedRoute->pluginId).has_value()) {
        DeletePlugin(removedRoute->pluginId);
    }
    WARNLOG("Plugin 连续健康探测失败，实例已驱逐: plugin_id=%s instance_id=%s reason=%s",
            removedRoute->pluginId.c_str(), removedRoute->instanceId.c_str(), reason);
    if (m_regService) {
        m_regService->NotifyAlgorithmsChanged();
    }
    return true;
}

void WorkerComponent::HandleExpiredRoutes(const std::vector<PluginRoute>& expiredRoutes)
{
    if (expiredRoutes.empty()) {
        return;
    }
    for (const auto& route : expiredRoutes) {
        RemoveChannel(route);
        m_taskCoordinator->FailBindingsForInstance(route.instanceId, "Plugin 租约已过期");
        if (!m_registry->FindRoute(route.pluginId).has_value()) {
            DeletePlugin(route.pluginId);
        }
        WARNLOG("插件租约已过期: plugin_id=%s instance_id=%s", route.pluginId.c_str(), route.instanceId.c_str());
    }
    if (m_regService) {
        m_regService->NotifyAlgorithmsChanged();
    }
}

void WorkerComponent::RemoveChannel(const PluginRoute& route)
{
    std::lock_guard<bthread::Mutex> lock(m_channelMutex);
    m_channels.erase(BuildChannelKey(route));
}

// ========== 健康探测（层 3） ==========

void WorkerComponent::StartHealthProbe()
{
    bool expected = false;
    if (!m_healthProbeRunning.compare_exchange_strong(expected, true)) {
        return;  // 已启动
    }
    if (bthread_start_background(&m_healthProbeBthread, nullptr, &WorkerComponent::HealthProbeRoutine, this) != 0) {
        m_healthProbeRunning.store(false);
        ERRLOG("failed to start health probe bthread");
    } else {
        m_healthProbeStarted = true;
    }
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

void WorkerComponent::StartTaskMonitor()
{
    m_taskCoordinator->Start();
}

void WorkerComponent::StopTaskMonitor()
{
    m_taskCoordinator->Stop();
}

void WorkerComponent::StartTask(const dcp::v1::StartTaskRequest& request, dcp::v1::StartTaskResponse* response)
{
    m_taskCoordinator->StartTask(request, response);
}

void WorkerComponent::GetTask(const dcp::v1::GetTaskRequest& request, dcp::v1::GetTaskResponse* response) const
{
    m_taskCoordinator->GetTask(request, response);
}

void WorkerComponent::CalculateTask(const dcp::v1::CalculateTaskRequest& request,
                                    dcp::v1::CalculateTaskResponse* response)
{
    const nlohmann::json payload = nlohmann::json::parse(request.payload_json(), nullptr, false);
    if (!IsValidRouteKey(request.route_key()) || payload.is_discarded() || !payload.is_object()) {
        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_INVALID_ARGUMENT);
        response->mutable_status()->set_message("route_key 或 JSON payload 无效");
        return;
    }
    const auto target = SelectExecutionTarget(request.route_key());
    if (!target.has_value()) {
        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_NOT_FOUND);
        response->mutable_status()->set_message("route_key 无可用 Plugin 实例");
        return;
    }
    const PluginRoute route = ToPluginRoute(*target);
    const auto entry = GetOrCreateChannel(route);
    if (!entry || !entry->stub) {
        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_UNAVAILABLE);
        response->mutable_status()->set_message("无法连接 Plugin 实例");
        return;
    }

    dcp::plugin::v1::PluginExecuteRequest pluginRequest;
    pluginRequest.set_request_id(GenerateUuidV4());
    pluginRequest.set_plugin_id(target->pluginId);
    pluginRequest.set_payload_json(request.payload_json());
    pluginRequest.set_timeout_ms(static_cast<int32_t>(kDefaultPluginTimeoutMs));
    dcp::plugin::v1::PluginExecuteResponse pluginResponse;
    brpc::Controller controller;
    controller.set_timeout_ms(pluginRequest.timeout_ms());
    entry->stub->Execute(&controller, &pluginRequest, &pluginResponse, nullptr);
    if (controller.Failed()) {
        RecordPluginHealthFailure(route, "calculate transport failure");
        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_UNAVAILABLE);
        response->mutable_status()->set_message("Plugin 同步执行 RPC 失败: " + controller.ErrorText());
        return;
    }
    m_registry->RecordHealthSuccess(route.Identity());
    if (pluginResponse.code() != kPluginErrorOk) {
        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_INTERNAL_ERROR);
        response->mutable_status()->set_message(pluginResponse.message());
        return;
    }
    response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_OK);
    response->mutable_status()->set_message(pluginResponse.message());
    response->mutable_result()->CopyFrom(pluginResponse.result().result());
}

std::size_t WorkerComponent::ActiveTaskCount() const
{
    return m_taskCoordinator->ActiveTaskCount();
}

std::size_t WorkerComponent::MaxTaskCount() const
{
    return m_taskCoordinator->MaxTaskCount();
}

void WorkerComponent::SetTaskEventCallback(TaskCoordinator::EventCallback callback)
{
    m_taskCoordinator->SetEventCallback(std::move(callback));
}

void WorkerComponent::SetTaskLoadChangedCallback(TaskCoordinator::LoadChangedCallback callback)
{
    m_taskCoordinator->SetLoadChangedCallback(std::move(callback));
}

void* WorkerComponent::HealthProbeRoutine(void* arg)
{
    auto* self = static_cast<WorkerComponent*>(arg);
    int64_t nextHealthProbeUs = 0;
    while (self->m_healthProbeRunning.load(std::memory_order_acquire)) {
        self->HandleExpiredRoutes(self->m_registry->TakeExpiredRoutes());

        if (nextHealthProbeUs <= 0) {
            // 每轮先快照所有路由（ListAll 内部加锁拷贝），避免持锁发 RPC
            auto routes = self->m_registry->ListAll();
            for (const auto& route : routes) {
                if (!self->m_healthProbeRunning.load(std::memory_order_acquire)) {
                    break;
                }
                auto entry = self->GetOrCreateChannel(route);
                if (!entry || !entry->stub) {
                    self->RecordPluginHealthFailure(route, "no channel");
                    continue;
                }
                dcp::plugin::v1::PluginHealthCheckRequest hcReq;
                dcp::plugin::v1::PluginHealthCheckResponse hcResp;
                brpc::Controller cntl;
                cntl.set_timeout_ms(kHealthCheckRpcTimeoutMs);
                entry->stub->HealthCheck(&cntl, &hcReq, &hcResp, nullptr);
                if (cntl.Failed() || hcResp.code() != 0) {
                    self->RecordPluginHealthFailure(route, cntl.Failed() ? "rpc failed" : "unhealthy");
                } else {
                    self->m_registry->RecordHealthSuccess(route.Identity());
                }
            }
            nextHealthProbeUs = kHealthProbeIntervalUs;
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

// ========== 内部执行 ==========

bool WorkerComponent::ExecuteByPluginId(const std::string& pluginId,
                                        const dcp::plugin::v1::PluginExecuteRequest& request,
                                        dcp::plugin::v1::PluginExecuteResponse* response)
{
    // ① 查找路由
    auto route = m_registry->FindRoute(pluginId);
    if (!route.has_value()) {
        response->set_code(kPluginErrorUnknownAlgorithm);
        response->set_message("插件未注册: " + pluginId);
        ERRLOG("plugin_id '%s' not found", pluginId.c_str());
        return false;
    }

    // ② 获取或创建 Channel
    auto entry = GetOrCreateChannel(*route);
    if (!entry || !entry->stub) {
        response->set_code(kPluginErrorTransportError);
        response->set_message("无法连接插件实例: " + route->advertisedEndpoint);
        return false;
    }

    // ③ 构造请求，保留原始 request_id 与超时
    dcp::plugin::v1::PluginExecuteRequest execRequest;
    execRequest.set_algorithm(request.algorithm());
    execRequest.set_payload_json(request.payload_json());
    execRequest.set_plugin_id(pluginId);
    execRequest.set_request_id(request.request_id());
    execRequest.set_timeout_ms(request.timeout_ms() > 0 ? request.timeout_ms()
                                                        : static_cast<int32_t>(kDefaultPluginTimeoutMs));

    INFOLOG("plugin_id=%s function=%s payload_len=%zu", pluginId.c_str(), request.algorithm().c_str(),
            request.payload_json().size());

    // ④ 执行 RPC
    brpc::Controller cntl;
    cntl.set_timeout_ms(execRequest.timeout_ms());
    entry->stub->Execute(&cntl, &execRequest, response, nullptr);

    if (cntl.Failed()) {
        WARNLOG("插件执行 RPC 失败: plugin_id=%s instance_id=%s endpoint=%s error=%s", pluginId.c_str(),
                route->instanceId.c_str(), route->advertisedEndpoint.c_str(), cntl.ErrorText().c_str());
        RecordPluginHealthFailure(*route, "execute transport failure");
        response->set_code(kPluginErrorTransportError);
        response->set_message(std::string("插件执行 RPC 失败: ") + cntl.ErrorText());
        return false;
    }

    m_registry->RecordHealthSuccess(route->Identity());

    return true;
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

void WorkerComponent::SavePlugin(const std::string& pluginId, int port, const std::string& version, int catalogId,
                                 const std::string& modelInfoJson, const std::vector<std::string>& algorithms,
                                 const std::string& type)
{
    if (!m_metadataStore)
        return;
    PluginMetadata metadata;
    metadata.pluginId = pluginId;
    metadata.port = port;
    metadata.pluginVersion = version;
    metadata.catalogId = catalogId;
    metadata.modelInfoJson = modelInfoJson;
    metadata.algorithms = algorithms;
    metadata.pluginType = type;
    if (!m_metadataStore->Upsert(metadata)) {
        WARNLOG("插件元数据持久化降级，实时路由保持可用: plugin_id=%s error=%s", pluginId.c_str(),
                m_metadataStore->LastError().c_str());
    }
}

void WorkerComponent::DeletePlugin(const std::string& pluginId)
{
    if (m_metadataStore && !m_metadataStore->Remove(pluginId)) {
        WARNLOG("删除插件元数据失败: plugin_id=%s error=%s", pluginId.c_str(), m_metadataStore->LastError().c_str());
    }
}

std::vector<dcp::v1::PluginInfo> WorkerComponent::GetPluginsInfo() const
{
    auto livePlugins = ListLivePluginInfos();
    if (!m_metadataStore) {
        return livePlugins;
    }

    std::unordered_map<std::string, PluginMetadata> metadataByPluginId;
    for (auto& metadata : m_metadataStore->List()) {
        metadataByPluginId.emplace(metadata.pluginId, std::move(metadata));
    }
    for (auto& plugin : livePlugins) {
        const auto metadataIterator = metadataByPluginId.find(plugin.plugin_id());
        if (metadataIterator == metadataByPluginId.end()) {
            continue;
        }
        const PluginMetadata& metadata = metadataIterator->second;
        plugin.set_port(metadata.port);
        plugin.set_plugin_version(metadata.pluginVersion);
        plugin.set_catalog_id(metadata.catalogId);
        plugin.set_model_info(metadata.modelInfoJson);
        plugin.set_plugin_type(metadata.pluginType);
        plugin.clear_algorithms();
        for (const auto& algorithm : metadata.algorithms) {
            plugin.add_algorithms(algorithm);
        }
    }
    return livePlugins;
}

std::vector<dcp::v1::PluginInfo> WorkerComponent::ListLivePluginInfos() const
{
    std::vector<dcp::v1::PluginInfo> result;
    const auto routes = m_registry->ListAll();
    result.reserve(routes.size());
    for (const auto& route : routes) {
        dcp::v1::PluginInfo plugin;
        plugin.set_plugin_id(route.pluginId);
        plugin.set_plugin_version(route.pluginVersion);
        plugin.set_catalog_id(route.modelId);
        plugin.set_model_info(route.modelInfo);
        plugin.set_port(route.port);
        plugin.set_instance_id(route.instanceId);
        plugin.set_advertised_endpoint(route.advertisedEndpoint);
        plugin.set_metadata_digest(route.metadataDigest);
        plugin.set_plugin_type(route.pluginType);
        for (const auto& function : route.functions) {
            plugin.add_algorithms(function);
        }
        result.push_back(std::move(plugin));
    }
    return result;
}

std::vector<std::string> WorkerComponent::ListSupportedRouteKeys() const
{
    std::vector<std::string> routeKeys;
    for (const auto& route : m_registry->ListAll()) {
        routeKeys.push_back(route.routeKey);
    }
    std::sort(routeKeys.begin(), routeKeys.end());
    routeKeys.erase(std::unique(routeKeys.begin(), routeKeys.end()), routeKeys.end());
    return routeKeys;
}

std::vector<std::pair<std::string, std::string>> WorkerComponent::ListLegacyPluginRoutes() const
{
    std::vector<std::pair<std::string, std::string>> mappings;
    for (const auto& route : m_registry->ListAll()) {
        mappings.push_back({route.pluginId, route.routeKey});
    }
    std::sort(mappings.begin(), mappings.end());
    mappings.erase(std::unique(mappings.begin(), mappings.end()), mappings.end());
    return mappings;
}

// ========== Channel 池 ==========

std::string WorkerComponent::BuildChannelKey(const PluginRoute& route)
{
    return route.advertisedEndpoint + "|" + route.instanceId;
}

std::shared_ptr<WorkerComponent::ChannelEntry> WorkerComponent::GetOrCreateChannel(const PluginRoute& route)
{
    std::lock_guard<bthread::Mutex> lock(m_channelMutex);

    const std::string channelKey = BuildChannelKey(route);
    auto it = m_channels.find(channelKey);
    if (it != m_channels.end()) {
        return it->second;
    }

    // 新建 Channel
    auto entry = std::make_shared<ChannelEntry>();

    brpc::ChannelOptions options;
    options.protocol = kBrpcProtocol;
    options.connect_timeout_ms = 3000;
    options.timeout_ms = kDefaultPluginTimeoutMs;
    options.max_retry = 0;

    if (entry->channel.Init(route.advertisedEndpoint.c_str(), &options) != 0) {
        ERRLOG("无法初始化插件 Channel: endpoint=%s", route.advertisedEndpoint.c_str());
        return nullptr;
    }

    entry->stub = std::make_unique<dcp::plugin::v1::PluginRuntimeService_Stub>(&entry->channel);
    m_channels[channelKey] = entry;

    INFOLOG("插件 Channel 已创建: endpoint=%s instance_id=%s", route.advertisedEndpoint.c_str(),
            route.instanceId.c_str());
    return entry;
}

std::optional<PluginExecutionTarget> WorkerComponent::SelectExecutionTarget(const std::string& routeKey)
{
    const auto route = m_registry->SelectByRouteKey(routeKey);
    if (!route.has_value()) {
        return std::nullopt;
    }
    return PluginExecutionTarget{route->routeKey, route->pluginId, route->instanceId, route->advertisedEndpoint};
}

ExecutionStartDispatchResult WorkerComponent::DispatchStartExecution(const PluginExecutionTarget& target,
                                                                     const std::string& jobId,
                                                                     const std::string& payloadJson)
{
    const auto channelEntry = GetOrCreateChannel(ToPluginRoute(target));
    if (!channelEntry || !channelEntry->stub) {
        return {ExecutionStartDispatchStatus::kRejected, "无法连接 Plugin 实例"};
    }
    dcp::plugin::v1::StartExecutionRequest request;
    request.set_job_id(jobId);
    request.set_plugin_id(target.pluginId);
    request.set_instance_id(target.instanceId);
    request.set_payload_json(payloadJson);
    dcp::plugin::v1::StartExecutionResponse response;
    brpc::Controller controller;
    channelEntry->stub->StartExecution(&controller, &request, &response, nullptr);
    if (controller.Failed()) {
        return {ExecutionStartDispatchStatus::kUncertain, controller.ErrorText()};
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
    const auto channelEntry = GetOrCreateChannel(ToPluginRoute(target));
    if (!channelEntry || !channelEntry->stub) {
        return result;
    }
    dcp::plugin::v1::GetExecutionRequest request;
    request.set_job_id(jobId);
    request.set_plugin_id(target.pluginId);
    request.set_instance_id(target.instanceId);
    dcp::plugin::v1::GetExecutionResponse response;
    brpc::Controller controller;
    channelEntry->stub->GetExecution(&controller, &request, &response, nullptr);
    if (controller.Failed()) {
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
    route.pluginId = target.pluginId;
    route.instanceId = target.instanceId;
    route.advertisedEndpoint = target.rpcEndpoint;
    return route;
}

}  // namespace dcp
