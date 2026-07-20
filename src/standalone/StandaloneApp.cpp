/**
 * @file StandaloneApp.cpp
 * @brief 单机模式应用实现（统一架构）
 *
 * 复用 Master 路由作业核心，通过进程内回调连接 WorkerComponent。
 */

#include "StandaloneApp.h"

#include <filesystem>
#include <memory>
#include <sstream>
#include <stdexcept>

#include <brpc/server.h>

#include "Config/YamlReader.h"
#include "Gateway/MasterHttpGateway.h"
#include "Job/RouteJobCoordinator.h"
#include "Log/Log.h"
#include "PluginManager/PluginRegService.h"
#include "Scheduler/LegacyRouteResolver.h"
#include "Scheduler/WorkerDirectory.h"
#include "WorkerComponent.h"
#include "plugins/PluginConstants.h"

namespace dcp {

namespace {
constexpr char kLocalWorkerEndpoint[] = "standalone-local";
constexpr char kLocalWorkerInstanceId[] = "standalone-instance";
}  // namespace

StandaloneApp::StandaloneApp(const Options& options) : m_options(options) {}

StandaloneApp::~StandaloneApp()
{
    Stop();
}

bool StandaloneApp::InitMasterAndWorker()
{
    // 单机模式无并发配置项，沿用 WorkerComponent 默认上限 4；租约 TTL 与健康探测周期由配置注入。
    m_workerComponent =
        std::make_unique<WorkerComponent>(4, m_options.pluginLeaseTtlMs, m_options.healthProbeIntervalMs);

    // ZIP 插件元数据（plugin_id/catalog）由 model_manager 进程运行时自注册上报，
    // PluginMetaStore 在收到 RegisterPlugin RPC 时填充；框架侧不再启动期预注册。

    m_workerDirectory = std::make_unique<WorkerDirectory>();
    m_workerDirectory->RegisterWorker(kLocalWorkerEndpoint, kLocalWorkerInstanceId);
    m_legacyResolver = std::make_unique<LegacyRouteResolver>(m_workerDirectory.get());
    m_routeJobCoordinator = std::make_unique<RouteJobCoordinator>(
        m_workerDirectory.get(),
        [this](const WorkerDispatchTarget&, const std::string& jobId, const std::string& routeKey,
               const std::string& payloadJson) {
            dcp::v1::StartTaskRequest request;
            request.set_job_id(jobId);
            request.set_route_key(routeKey);
            request.set_payload_json(payloadJson);
            dcp::v1::StartTaskResponse response;
            m_workerComponent->StartTask(request, &response);
            return RouteJobDispatchResult{response.status().code(), response.status().message()};
        },
        [this](const WorkerDispatchTarget&, const std::string& routeKey, const std::string& payloadJson) {
            dcp::v1::CalculateTaskRequest request;
            request.set_route_key(routeKey);
            request.set_payload_json(payloadJson);
            dcp::v1::CalculateTaskResponse response;
            m_workerComponent->CalculateTask(request, &response);
            RouteCalculationDispatchResult result;
            result.code = response.status().code();
            result.message = response.status().message();
            result.result.CopyFrom(response.result());
            return result;
        });
    m_workerComponent->GetRegService()->SetAlgorithmsChangedCallback([this]() { RefreshLocalSnapshot(); });
    m_workerComponent->SetTaskLoadChangedCallback([this]() { RefreshLocalSnapshot(); });
    m_workerComponent->SetTaskEventCallback([this](const WorkerTaskEvent& event) {
        dcp::v1::ReportJobEventRequest request;
        request.set_endpoint(kLocalWorkerEndpoint);
        request.set_worker_instance_id(kLocalWorkerInstanceId);
        request.set_job_id(event.jobId);
        request.set_event_revision(event.eventRevision);
        request.set_state(event.state);
        request.set_progress_percent(event.progressPercent);
        request.mutable_result()->CopyFrom(event.result);
        request.set_error_message(event.errorMessage);
        m_routeJobCoordinator->ApplyEvent(request);
    });
    RefreshLocalSnapshot();
    m_httpGateway = std::make_unique<MasterHttpGateway>(m_routeJobCoordinator.get(), m_legacyResolver.get());

    return true;
}

bool StandaloneApp::InitServer()
{
    m_server = std::make_unique<brpc::Server>();

    // allow_http_body_to_pb = false：与 MasterApp 保持一致，由 MasterHttpGateway 解析 HTTP body。
    brpc::ServiceOptions svcOpts;
    svcOpts.ownership = brpc::SERVER_DOESNT_OWN_SERVICE;
    svcOpts.restful_mappings = kMasterRestfulMapping;
    svcOpts.allow_http_body_to_pb = false;
    if (m_server->AddService(m_httpGateway.get(), svcOpts) != 0) {
        ERRLOG("无法注册 Master 北向服务");
        return false;
    }

    if (m_server->AddService(m_workerComponent->GetRegService(), brpc::SERVER_DOESNT_OWN_SERVICE) != 0) {
        ERRLOG("无法注册插件注册服务");
        return false;
    }

    brpc::ServerOptions opts;
    opts.idle_timeout_sec = -1;

    if (m_server->Start(m_options.port, &opts) != 0) {
        ERRLOG("无法在端口 %d 启动 Standalone 服务", m_options.port);
        return false;
    }

    m_started = true;
    return true;
}

void StandaloneApp::LogStartupInfo()
{
    auto models = m_workerComponent->ListPlugins();
    if (models.empty()) {
        INFOLOG("Standalone 已在端口 %d 启动，Worker 注册服务使用同一端口，当前尚无插件注册", m_options.port);
    } else {
        std::ostringstream modelStream;
        for (const auto& model : models) {
            modelStream << model << " ";
        }
        INFOLOG("Standalone 已在端口 %d 启动，已注册模型：%s", m_options.port, modelStream.str().c_str());
    }
    INFOLOG("Worker plugin reg service ready — containers can register via RegisterPlugin RPC");
}

bool StandaloneApp::Start()
{
    if (m_started) {
        return true;  // 幂等
    }

    if (!InitMasterAndWorker()) {
        return false;
    }

    // 初始化 SQLite 插件元数据存储（Worker 查询接口的展示数据源）。
    // 放在 InitServer 之前确保插件注册时即可持久化到 SQLite。
    // 失败不阻止启动：插件注册、实时模型查询与执行仍可用，仅持久化展示信息降级。
    if (!m_workerComponent->InitDatabase(m_options.pluginDatabasePath)) {
        ERRLOG("无法初始化 SQLite 插件元数据存储");
    }

    // 装配持久化回调：RegisterPlugin 成功后写入 SQLite（与分布式 WorkerApp::Start() 一致）
    m_workerComponent->GetRegService()->SetPersistCallback(
        [this](const std::string& pluginId, int port, const std::string& version, int catalogId,
               const std::string& modelInfo, const std::vector<std::string>& algorithms, const std::string& type) {
            m_workerComponent->SavePlugin(pluginId, port, version, catalogId, modelInfo, algorithms, type);
        });

    // 装配移除回调：UnregisterPlugin / 驱逐时删除 SQLite 记录
    m_workerComponent->GetRegService()->SetRemoveCallback(
        [this](const std::string& pluginId) { m_workerComponent->DeletePlugin(pluginId); });
    m_workerComponent->GetRegService()->SetAllowedEndpointHosts(m_options.allowedPluginEndpointHosts);

    // 启动健康探测：清理崩溃且永不重注册的插件残留路由（层 3）
    m_workerComponent->StartHealthProbe();
    m_workerComponent->StartTaskMonitor();

    if (!InitServer()) {
        return false;
    }

    m_routeJobCoordinator->Start();

    LogStartupInfo();

    return true;
}

void StandaloneApp::RunUntilAskedToQuit()
{
    if (m_server) {
        m_server->RunUntilAskedToQuit();
    }
}

void StandaloneApp::Stop()
{
    if (!m_started) {
        return;
    }
    // 步骤 1：先停 RPC Server，不再接收新请求
    if (m_server) {
        m_server->Stop(0);
        m_server->Join();
        m_server.reset();
    }
    m_httpGateway.reset();
    if (m_routeJobCoordinator) {
        m_routeJobCoordinator->Stop();
    }
    // 步骤 2：停止任务后清理 Worker 路由与 Channel。
    if (m_workerComponent) {
        m_workerComponent->StopAll();
        m_workerComponent.reset();
    }
    m_routeJobCoordinator.reset();
    m_legacyResolver.reset();
    m_workerDirectory.reset();
    m_started = false;
    INFOLOG("Standalone stopped");
}

void StandaloneApp::QueryJob(const std::string& jobId, dcp::v1::QueryJobResponse* response)
{
    if (!m_routeJobCoordinator) {
        return;
    }
    const auto record = m_routeJobCoordinator->GetJob(jobId);
    if (!record.has_value()) {
        response->set_code(1002);
        response->set_message("Job 不存在");
        return;
    }
    response->set_found(true);
    response->set_job_id(record->jobId);
    response->set_progress(static_cast<double>(record->progressPercent) / 100.0);
    response->mutable_result()->CopyFrom(record->result);
}

void StandaloneApp::RefreshLocalSnapshot()
{
    if (!m_legacyResolver || !m_workerComponent) {
        return;
    }
    WorkerPluginSnapshot snapshot;
    snapshot.endpoint = kLocalWorkerEndpoint;
    snapshot.workerInstanceId = kLocalWorkerInstanceId;
    snapshot.revision = ++m_localSnapshotRevision;
    snapshot.supportedRouteKeys = m_workerComponent->ListSupportedRouteKeys();
    snapshot.activeTasks = static_cast<std::uint32_t>(m_workerComponent->ActiveTaskCount());
    snapshot.maxTasks = static_cast<std::uint32_t>(m_workerComponent->MaxTaskCount());
    snapshot.compatibilityPlugins = m_workerComponent->ListLivePluginInfos();
    for (const auto& mapping : m_workerComponent->ListLegacyPluginRoutes()) {
        dcp::v1::LegacyPluginRoute route;
        route.set_plugin_id(mapping.first);
        route.set_route_key(mapping.second);
        snapshot.legacyPluginRoutes.push_back(std::move(route));
    }
    // 拆分应用：兼容字段校验+存储走 LegacyRouteResolver，route_key 核心走 WorkerDirectory。
    const SnapshotApplyResult result = m_legacyResolver->ApplySnapshotWithCompat(snapshot);
    if (!result.IsAccepted()) {
        WARNLOG("Standalone 本地能力快照更新失败：%s", result.message.c_str());
    }
}

StandaloneProcessConfig LoadStandaloneProcessConfig(const std::filesystem::path& path)
{
    const YamlReader reader(path);
    StandaloneProcessConfig config;
    config.appOptions.port = reader.GetOr<int>("standalone.port", config.appOptions.port);
    config.appOptions.pluginDatabasePath =
        reader.GetOr<std::string>("standalone.plugin_database_path", config.appOptions.pluginDatabasePath);
    config.appOptions.allowedPluginEndpointHosts = reader.GetOr<std::vector<std::string>>(
        "standalone.allowed_plugin_endpoint_hosts", config.appOptions.allowedPluginEndpointHosts);
    config.appOptions.pluginLeaseTtlMs =
        reader.GetOr<std::int64_t>("standalone.plugin_lease_ttl_ms", config.appOptions.pluginLeaseTtlMs);
    config.appOptions.healthProbeIntervalMs =
        reader.GetOr<std::int64_t>("standalone.health_probe_interval_ms", config.appOptions.healthProbeIntervalMs);
    config.logging = log::LoadLogConfig(reader);

    if (config.appOptions.port <= 0 || config.appOptions.port > 65535 || config.appOptions.pluginDatabasePath.empty() ||
        config.appOptions.pluginLeaseTtlMs <= 0 || config.appOptions.healthProbeIntervalMs <= 0) {
        throw std::runtime_error("Standalone 配置值无效");
    }
    return config;
}

}  // namespace dcp
