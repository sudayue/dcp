/**
 * @file StandaloneApp.cpp
 * @brief 单机模式应用实现（统一架构）
 *
 * 复用 Master 路由与 Job 管理核心，通过进程内 Adapter 连接 TaskService。
 */

#include "StandaloneApp.h"

#include <algorithm>
#include <cstdint>
#include <memory>
#include <utility>

#include <unistd.h>

#include <brpc/server.h>

#include <google/protobuf/util/json_util.h>

#include "Http/HttpGateway.h"
#include "Job/JobService.h"
#include "Job/JobRegistry.h"
#include "Log/Log.h"
#include "Plugin/PluginDirectory.h"
#include "Plugin/PluginClient.h"
#include "Plugin/PluginService.h"
#include "Plugin/PluginRegistrationRpc.h"
#include "Runtime/RuntimeDb.h"
#include "Task/TaskService.h"
#include "Worker/WorkerService.h"
#include "plugins/PluginConstants.h"

namespace dcp {

namespace {
constexpr char kLocalWorkerEndpoint[] = "standalone-local";
constexpr char kLocalWorkerInstanceId[] = "standalone-instance";

JobState MapToInternalJobState(TaskExecutionState state)
{
    switch (state) {
        case TaskExecutionState::kPending:
            return JobState::kPending;
        case TaskExecutionState::kRunning:
            return JobState::kRunning;
        case TaskExecutionState::kSucceeded:
            return JobState::kSucceeded;
        case TaskExecutionState::kFailed:
            return JobState::kFailed;
        case TaskExecutionState::kUnspecified:
        default:
            return JobState::kPending;
    }
}

WorkerCallStatus MapResultCodeToCallStatus(ResultCode code)
{
    switch (code) {
        case ResultCode::kOk:
            return WorkerCallStatus::kOk;
        case ResultCode::kInvalidArgument:
            return WorkerCallStatus::kInvalidArgument;
        case ResultCode::kNotFound:
            return WorkerCallStatus::kNotFound;
        case ResultCode::kAlreadyExists:
            return WorkerCallStatus::kAlreadyExists;
        case ResultCode::kUnavailable:
            return WorkerCallStatus::kUnavailable;
        case ResultCode::kTimeout:
            return WorkerCallStatus::kUnavailable;
        case ResultCode::kInternalError:
            return WorkerCallStatus::kInternal;
        case ResultCode::kNotSupported:
            return WorkerCallStatus::kInvalidArgument;
    }
    return WorkerCallStatus::kInternal;
}

WorkerCallStatus MapExecutionResultToCallStatus(ResultCode code, WorkerExecutionFailureReason reason)
{
    if (code != ResultCode::kUnavailable) {
        return MapResultCodeToCallStatus(code);
    }
    switch (reason) {
        case WorkerExecutionFailureReason::kCapacityExhausted:
            return WorkerCallStatus::kCapacityExhausted;
        case WorkerExecutionFailureReason::kRejected:
            return WorkerCallStatus::kRejected;
        case WorkerExecutionFailureReason::kInternal:
            return WorkerCallStatus::kInternal;
        case WorkerExecutionFailureReason::kNone:
            return WorkerCallStatus::kUnavailable;
    }
    return WorkerCallStatus::kInternal;
}

/** @brief 构建进程内执行端口，将 JobExecutionPort 调用转发到 TaskService */
JobExecutionPort BuildLocalExecutionPort(TaskService& taskService)
{
    JobExecutionPort port;
    port.startTask = [&taskService](const WorkerDispatchTarget&, const StartTaskCommand& command) {
        const TaskStartCommand taskCommand{command.jobId, command.routeKey, command.payloadJson};
        const TaskStartResult result = taskService.StartTask(taskCommand);
        const WorkerCallStatus status = MapExecutionResultToCallStatus(result.status.code, result.failureReason);
        return StartTaskResult{status, result.status.message};
    };
    port.calculate = [&taskService](const WorkerDispatchTarget&, const CalculateCommand& command) {
        const TaskCalculateCommand taskCommand{command.routeKey, command.payloadJson};
        const TaskCalculateResult result = taskService.Calculate(taskCommand);
        const WorkerCallStatus status = MapExecutionResultToCallStatus(result.status.code, result.failureReason);
        return CalculateResult{status, result.resultJson, result.status.message};
    };
    port.getTask = [&taskService](const WorkerDispatchTarget&, const QueryTaskCommand& command) {
        const TaskQuery query{command.jobId};
        const TaskQueryResult result = taskService.GetTask(query);

        QueryTaskResult queryResult;
        queryResult.status = MapResultCodeToCallStatus(result.status.code);
        queryResult.message = result.status.message;
        if (result.status.code != ResultCode::kOk || result.jobId != command.jobId ||
            result.state == TaskExecutionState::kUnspecified || result.progressPercent > 100) {
            return queryResult;
        }
        queryResult.fetched = true;
        queryResult.state = MapToInternalJobState(result.state);
        queryResult.progressPercent = result.progressPercent;
        queryResult.resultJson = result.resultJson;
        queryResult.errorMessage = result.errorMessage;
        return queryResult;
    };
    return port;
}

}  // namespace

StandaloneApp::StandaloneApp(const Options& options) : m_options(options) {}

StandaloneApp::~StandaloneApp()
{
    Stop();
}

bool StandaloneApp::InitMasterAndWorker()
{
    // 单机模式无并发配置项，沿用 TaskService 默认上限 4；Plugin 生命周期策略由 Service 接管。
    m_jobRegistry = std::make_unique<JobRegistry>();

    RuntimeDbOptions runtimeDbOptions;
    runtimeDbOptions.dbPath = m_options.pluginRuntimeDatabasePath;
    runtimeDbOptions.mode = "standalone";
    m_runtimeDb = std::make_unique<RuntimeDb>(runtimeDbOptions);
    if (!m_runtimeDb->Initialize(static_cast<int>(getpid()))) {
        WARNLOG("RuntimeDb 初始化失败，Standalone 将继续运行但无本机状态投影");
    }

    WorkerServiceOptions workerServiceOptions;
    workerServiceOptions.snapshotTtl = kStandaloneWorkerSnapshotTtl;
    workerServiceOptions.firstSnapshotGracePeriod = kStandaloneWorkerSnapshotTtl;
    m_workerService = std::make_unique<WorkerService>(std::move(workerServiceOptions), *m_jobRegistry, *m_runtimeDb);

    PluginDirectoryOptions directoryOptions;
    directoryOptions.defaultLeaseTtl = std::chrono::milliseconds(m_options.pluginLeaseTtlMs);
    m_pluginDirectory = std::make_unique<PluginDirectory>(std::move(directoryOptions));
    m_pluginClient = std::make_unique<PluginClient>();

    PluginServiceOptions serviceOptions;
    serviceOptions.probeInterval = std::chrono::milliseconds(m_options.healthProbeIntervalMs);
    serviceOptions.failureThreshold = 2;
    serviceOptions.leaseTtlMs = m_options.pluginLeaseTtlMs;
    // 构造期固定接线：能力变化刷新本地快照，插件移除联动 TaskService
    serviceOptions.algorithmsChangedCallback = [this]() { RefreshLocalSnapshot(); };
    serviceOptions.removedCallback = [this](const worker::PluginRemoved& removed) {
        if (m_taskService) {
            m_taskService->OnPluginRemoved(removed);
        }
    };
    m_pluginService = std::make_unique<PluginService>(std::move(serviceOptions), *m_pluginDirectory, *m_pluginClient);
    m_registrationRpc = std::make_unique<PluginRegistrationRpc>(*m_pluginService, m_options.pluginLeaseTtlMs);

    // 构造期固定接线：负载变化刷新本地快照，任务事件转发 JobService
    TaskServiceCallbacks taskCallbacks;
    taskCallbacks.taskLoadChanged = [this]() { RefreshLocalSnapshot(); };
    taskCallbacks.taskEvent = [this](const WorkerTaskEvent& event) {
        if (!m_jobService) {
            return;
        }
        WorkerJobEvent internalEvent;
        internalEvent.endpoint = kLocalWorkerEndpoint;
        internalEvent.workerInstanceId = kLocalWorkerInstanceId;
        internalEvent.jobId = event.jobId;
        internalEvent.revision = event.eventRevision;
        internalEvent.state = MapToInternalJobState(event.state);
        internalEvent.progressPercent = event.progressPercent;
        internalEvent.resultJson = event.result;
        internalEvent.errorMessage = event.errorMessage;
        m_jobService->ApplyEvent(internalEvent);
    };
    m_taskService = std::make_unique<TaskService>(TaskServiceOptions{}, *m_pluginService, std::move(taskCallbacks));

    m_workerService->RegisterWorker(kLocalWorkerEndpoint, kLocalWorkerInstanceId);
    m_jobService =
        std::make_unique<JobService>(*m_jobRegistry, *m_workerService, BuildLocalExecutionPort(*m_taskService));
    RefreshLocalSnapshot();
    m_httpGateway = std::make_unique<HttpGateway>(*m_workerService, *m_jobService);

    return true;
}

bool StandaloneApp::InitServer()
{
    m_server = std::make_unique<brpc::Server>();

    // allow_http_body_to_pb = false：与 MasterApp 保持一致，由 HttpGateway 解析 HTTP body。
    brpc::ServiceOptions svcOpts;
    svcOpts.ownership = brpc::SERVER_DOESNT_OWN_SERVICE;
    svcOpts.restful_mappings = kMasterRestfulMapping;
    svcOpts.allow_http_body_to_pb = false;
    if (m_server->AddService(m_httpGateway.get(), svcOpts) != 0) {
        ERRLOG("无法注册 Master 北向服务");
        return false;
    }

    if (m_server->AddService(m_registrationRpc.get(), brpc::SERVER_DOESNT_OWN_SERVICE) != 0) {
        ERRLOG("无法注册插件注册服务");
        return false;
    }

    brpc::ServerOptions opts;
    opts.idle_timeout_sec = -1;

    if (m_server->Start(m_options.port, &opts) != 0) {
        ERRLOG("无法在端口 %d 启动 Standalone 服务", m_options.port);
        return false;
    }

    return true;
}

void StandaloneApp::LogStartupInfo()
{
    const std::size_t pluginCount = m_pluginService->PluginCount();
    if (pluginCount == 0) {
        INFOLOG("Standalone 已在端口 %d 启动，Worker 注册服务使用同一端口，当前尚无插件注册", m_options.port);
    } else {
        INFOLOG("Standalone 已在端口 %d 启动，已注册 %zu 个插件实例", m_options.port, pluginCount);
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

    m_registrationRpc->SetAllowedEndpointHosts(m_options.allowedPluginEndpointHosts);

    // 启动健康探测：清理崩溃且永不重注册的插件残留路由（层 3）
    if (!m_pluginService->Start() || !m_taskService->Start()) {
        ERRLOG("Standalone Worker 子模块启动失败");
        Stop();
        return false;
    }

    if (!m_workerService->Start()) {
        ERRLOG("Standalone WorkerService 后台扫描启动失败");
        Stop();
        return false;
    }

    if (!m_jobService->Start()) {
        ERRLOG("Standalone Job 管理器后台扫描启动失败");
        Stop();
        return false;
    }

    if (!InitServer()) {
        Stop();
        return false;
    }

    // 本地 Master、Worker 子模块和 RPC Server 全部可用后再声明 ready。
    if (m_runtimeDb->IsAvailable() && !m_runtimeDb->SetReady(true)) {
        WARNLOG("RuntimeDb ready 投影失败，Standalone 业务服务保持运行");
    }
    m_started.store(true, std::memory_order_release);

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
    if (!m_started.load(std::memory_order_acquire) && !m_server && !m_taskService && !m_pluginService &&
        !m_jobService && !m_workerService && !m_runtimeDb) {
        return;
    }
    m_started.store(false, std::memory_order_release);

    // 一进入停止流程即撤销 ready，再停止对外服务。
    if (m_runtimeDb && m_runtimeDb->IsAvailable() && !m_runtimeDb->SetReady(false)) {
        WARNLOG("RuntimeDb ready=0 投影失败");
    }

    // 步骤 1：先停 RPC Server，不再接收新请求
    if (m_server) {
        m_server->Stop(0);
        m_server->Join();
        m_server.reset();
    }
    // TaskService 停止期间仍可能投递最后的 JobEvent，因此保持 JobService 存活。
    // 事件与快照回调均为构造期固定接线，无需运行期解绑。
    if (m_taskService) {
        m_taskService->Stop();
    }
    if (m_jobService) {
        m_jobService->Stop();
    }
    if (m_workerService) {
        m_workerService->Stop();
    }
    if (m_pluginService) {
        m_pluginService->Stop();
    }
    m_httpGateway.reset();
    m_jobService.reset();
    m_taskService.reset();
    m_registrationRpc.reset();
    m_pluginService.reset();
    m_pluginClient.reset();
    m_pluginDirectory.reset();
    m_workerService.reset();
    m_jobRegistry.reset();
    if (m_runtimeDb) {
        m_runtimeDb->Close();
        m_runtimeDb.reset();
    }
    INFOLOG("Standalone stopped");
}

void StandaloneApp::QueryJob(const std::string& jobId, dcp::v1::QueryJobResponse* response)
{
    if (!m_jobService) {
        return;
    }
    const auto record = m_jobService->GetJob(jobId);
    if (!record.has_value()) {
        response->set_code(1002);
        response->set_message("Job 不存在");
        return;
    }
    response->set_found(true);
    response->set_job_id(record->jobId);
    response->set_progress(static_cast<double>(record->progressPercent) / 100.0);
    if (!record->resultJson.empty()) {
        google::protobuf::util::JsonStringToMessage(record->resultJson, response->mutable_result());
    }
}

void StandaloneApp::RefreshLocalSnapshot()
{
    if (!m_workerService || !m_taskService || !m_pluginService) {
        return;
    }
    WorkerSnapshot snapshot;
    snapshot.endpoint = kLocalWorkerEndpoint;
    snapshot.workerInstanceId = kLocalWorkerInstanceId;
    snapshot.revision = ++m_localSnapshotRevision;

    auto projection = m_pluginService->CaptureProjection();
    for (const auto& instance : projection.plugins) {
        const std::string routeKey = PluginDirectory::BuildRouteKey(instance.descriptor);

        PluginView plugin;
        plugin.instanceId = instance.instanceId;
        plugin.rpcEndpoint = instance.rpcEndpoint;
        plugin.processId = instance.processId;
        plugin.pluginId = instance.descriptor.pluginId;
        plugin.contractDigest = instance.descriptor.contractDigest;
        plugin.kind = instance.descriptor.kind == worker::PluginKind::kHost ? PluginKind::kHost : PluginKind::kModel;
        plugin.capabilities = instance.descriptor.capabilities;
        plugin.modelInfoJson = instance.descriptor.modelInfoJson;
        plugin.routeKey = routeKey;

        snapshot.plugins.push_back(std::move(plugin));
        snapshot.supportedRouteKeys.push_back(routeKey);
    }
    std::sort(snapshot.supportedRouteKeys.begin(), snapshot.supportedRouteKeys.end());
    snapshot.supportedRouteKeys.erase(
        std::unique(snapshot.supportedRouteKeys.begin(), snapshot.supportedRouteKeys.end()),
        snapshot.supportedRouteKeys.end());

    snapshot.activeTasks = static_cast<std::uint32_t>(m_taskService->ActiveTaskCount());
    snapshot.maxTasks = static_cast<std::uint32_t>(m_taskService->MaxTaskCount());
    const SnapshotApplyResult result = m_workerService->ApplySnapshot(snapshot);
    if (!result.IsAccepted()) {
        WARNLOG("Standalone 本地能力快照更新失败：%s", result.message.c_str());
    }
}

}  // namespace dcp
