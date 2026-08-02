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

#include "Http/HttpGateway.h"
#include "Job/JobService.h"
#include "Job/JobRegistry.h"
#include "Log/Log.h"
#include "Plugin/PluginDirectory.h"
#include "Plugin/PluginClient.h"
#include "Plugin/PluginService.h"
#include "Plugin/PluginRegistrationRpc.h"
#include "Protocol/StructJson.h"
#include "Runtime/RuntimeDb.h"
#include "Task/TaskService.h"
#include "Worker/WorkerService.h"
#include "Worker/WorkerTaskClient.h"
#include "plugins/PluginConstants.h"

#include <google/protobuf/util/json_util.h>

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

WorkerCallFailureReason MapTaskFailureReason(WorkerExecutionFailureReason reason)
{
    switch (reason) {
        case WorkerExecutionFailureReason::kNone:
            return WorkerCallFailureReason::kNone;
        case WorkerExecutionFailureReason::kCapacityExhausted:
            return WorkerCallFailureReason::kCapacityExhausted;
        case WorkerExecutionFailureReason::kRejected:
            return WorkerCallFailureReason::kWorkerRejected;
        case WorkerExecutionFailureReason::kInternal:
            return WorkerCallFailureReason::kInternal;
    }
    return WorkerCallFailureReason::kInternal;
}

dcp::v1::OperationCode MapToProtoOperationCode(ResultCode code)
{
    switch (code) {
        case ResultCode::kOk:
            return dcp::v1::OPERATION_CODE_OK;
        case ResultCode::kInvalidArgument:
            return dcp::v1::OPERATION_CODE_INVALID_ARGUMENT;
        case ResultCode::kNotFound:
            return dcp::v1::OPERATION_CODE_NOT_FOUND;
        case ResultCode::kAlreadyExists:
            return dcp::v1::OPERATION_CODE_ALREADY_EXISTS;
        case ResultCode::kUnavailable:
            return dcp::v1::OPERATION_CODE_UNAVAILABLE;
        case ResultCode::kTimeout:
            return dcp::v1::OPERATION_CODE_TIMEOUT;
        case ResultCode::kInternalError:
            return dcp::v1::OPERATION_CODE_INTERNAL_ERROR;
        case ResultCode::kNotSupported:
            return dcp::v1::OPERATION_CODE_NOT_SUPPORTED;
    }
    return dcp::v1::OPERATION_CODE_INTERNAL_ERROR;
}

dcp::v1::JobState MapToProtoJobState(TaskExecutionState state)
{
    switch (state) {
        case TaskExecutionState::kPending:
            return dcp::v1::JOB_STATE_PENDING;
        case TaskExecutionState::kRunning:
            return dcp::v1::JOB_STATE_RUNNING;
        case TaskExecutionState::kSucceeded:
            return dcp::v1::JOB_STATE_SUCCEEDED;
        case TaskExecutionState::kFailed:
            return dcp::v1::JOB_STATE_FAILED;
        case TaskExecutionState::kUnspecified:
        default:
            return dcp::v1::JOB_STATE_UNSPECIFIED;
    }
}

/** @brief 将统一 Worker 执行接口映射到进程内 TaskService */
class LocalWorkerExecution final : public WorkerTaskClient
{
public:
    explicit LocalWorkerExecution(TaskService& taskService) : m_taskService(taskService) {}

    RouteJobDispatchResult StartTask(const StartTaskCommand& command) override
    {
        const TaskStartCommand taskCommand{command.jobId, command.routeKey, command.payloadJson};
        const TaskStartResult result = m_taskService.StartTask(taskCommand);
        return {MapToProtoOperationCode(result.status.code), result.status.message,
                MapTaskFailureReason(result.failureReason)};
    }

    RouteCalculationDispatchResult CalculateTask(const CalculateTaskCommand& command) override
    {
        const TaskCalculateCommand taskCommand{command.routeKey, command.payloadJson};
        const TaskCalculateResult result = m_taskService.Calculate(taskCommand);

        RouteCalculationDispatchResult dispatch;
        dispatch.code = MapToProtoOperationCode(result.status.code);
        dispatch.message = result.status.message;
        ParseJsonToStruct(result.resultJson, &dispatch.result);
        dispatch.failureReason = MapTaskFailureReason(result.failureReason);
        return dispatch;
    }

    RefreshTaskResult GetTask(const GetTaskCommand& command) override
    {
        const TaskQuery query{command.jobId};
        const TaskQueryResult result = m_taskService.GetTask(query);

        RefreshTaskResult refresh;
        refresh.code = MapToProtoOperationCode(result.status.code);
        refresh.message = result.status.message;
        refresh.failureReason = result.status.code == ResultCode::kOk ? WorkerCallFailureReason::kNone
                                                                      : WorkerCallFailureReason::kWorkerRejected;
        if (refresh.code != dcp::v1::OPERATION_CODE_OK || result.jobId != command.jobId ||
            MapToProtoJobState(result.state) == dcp::v1::JOB_STATE_UNSPECIFIED || result.progressPercent > 100) {
            return refresh;
        }
        refresh.fetched = true;
        refresh.state = MapToProtoJobState(result.state);
        refresh.progressPercent = result.progressPercent;
        ParseJsonToStruct(result.resultJson, &refresh.result);
        refresh.errorMessage = result.errorMessage;
        return refresh;
    }

private:
    TaskService& m_taskService;
};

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
    m_runtimeDb->Initialize(static_cast<int>(getpid()));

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
    m_workerExecution = std::make_unique<LocalWorkerExecution>(*m_taskService);
    m_jobService = std::make_unique<JobService>(*m_jobRegistry, *m_workerService, *m_workerExecution);
    RefreshLocalSnapshot();
    m_httpGateway = std::make_unique<HttpGateway>(*m_workerService, *m_workerExecution, *m_jobService);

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

    if (!InitServer()) {
        Stop();
        return false;
    }

    if (!m_jobService->Start()) {
        ERRLOG("Standalone Job 管理器后台扫描启动失败");
        Stop();
        return false;
    }
    m_started = true;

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
    if (!m_started && !m_server && !m_taskService && !m_pluginService && !m_jobService) {
        return;
    }
    m_started = false;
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
    if (m_pluginService) {
        m_pluginService->Stop();
    }
    if (m_jobService) {
        m_jobService->Stop();
    }
    m_httpGateway.reset();
    m_jobService.reset();
    m_workerExecution.reset();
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
    WorkerPluginSnapshot snapshot;
    snapshot.endpoint = kLocalWorkerEndpoint;
    snapshot.workerInstanceId = kLocalWorkerInstanceId;
    snapshot.revision = ++m_localSnapshotRevision;

    auto projection = m_pluginService->CaptureProjection();
    for (const auto& instance : projection.plugins) {
        dcp::v1::PluginInstanceSnapshot pluginSnapshot;
        const std::string routeKey = PluginDirectory::BuildRouteKey(instance.descriptor);
        pluginSnapshot.set_instance_id(instance.instanceId);
        pluginSnapshot.set_rpc_endpoint(instance.rpcEndpoint);
        pluginSnapshot.set_process_id(instance.processId);
        pluginSnapshot.mutable_plugin_descriptor()->set_plugin_id(instance.descriptor.pluginId);
        pluginSnapshot.mutable_plugin_descriptor()->set_contract_digest(instance.descriptor.contractDigest);
        if (instance.descriptor.kind == worker::PluginKind::kHost) {
            pluginSnapshot.mutable_plugin_descriptor()->set_type(dcp::v1::PLUGIN_TYPE_HOST);
            for (const auto& cap : instance.descriptor.capabilities) {
                pluginSnapshot.mutable_plugin_descriptor()->mutable_host()->add_capabilities(cap);
            }
        } else {
            pluginSnapshot.mutable_plugin_descriptor()->set_type(dcp::v1::PLUGIN_TYPE_MODEL);
            if (!instance.descriptor.capabilities.empty()) {
                pluginSnapshot.mutable_plugin_descriptor()->mutable_model()->set_algorithm(
                    instance.descriptor.capabilities.front());
            }
            if (!instance.descriptor.modelInfoJson.empty()) {
                pluginSnapshot.mutable_plugin_descriptor()->mutable_model()->set_model_info_json(
                    instance.descriptor.modelInfoJson);
            }
        }
        snapshot.plugins.push_back(std::move(pluginSnapshot));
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
