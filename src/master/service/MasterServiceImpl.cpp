/**
 * @file service/MasterServiceImpl.cpp
 * @brief Master 统一服务实现
 *
 * HTTP/RPC 适配层，核心业务委托：
 * - 作业分发 → JobDispatcher
 * - 作业/Worker 状态 → JobRuntime
 */

#include "MasterServiceImpl.h"

#include <filesystem>
#include <fstream>
#include <memory>

#include <bthread/bthread.h>
#include <brpc/channel.h>
#include <brpc/closure_guard.h>
#include <brpc/controller.h>
#include <brpc/http_status_code.h>
#include <butil/time.h>

#include "executor/RpcJobExecutor.h"
#include "JobModel.h"
#include "plugin/PluginUtils.h"
#include "utils/log.h"
#include "Metrics.h"
#include "plugin_runtime.pb.h"

namespace dcp {

const char* kRestfulMapping =
    "/api/v1/jobs/calculate => Calculate, "
    "/api/v1/jobs/submit => SubmitJob, "
    "/api/v1/jobs/status => QueryJob, "
    "/api/v1/algorithms => ListAlgorithms, "
    "/api/v1/plugins/load => LoadPlugin, "
    "/api/v1/plugins/unload => UnloadPlugin, "
    "/api/v1/plugins => ListPlugins";

namespace {

/// 将内部 ErrorCode 映射为 HTTP 状态码
int ErrorCodeToHttpStatus(int code)
{
    switch (static_cast<ErrorCode>(code)) {
        case ErrorCode::kOk:
            return brpc::HTTP_STATUS_OK;
        case ErrorCode::kInvalidArgument:
            return brpc::HTTP_STATUS_BAD_REQUEST;
        case ErrorCode::kNotFound:
            return brpc::HTTP_STATUS_NOT_FOUND;
        case ErrorCode::kConflict:
            return brpc::HTTP_STATUS_CONFLICT;
        case ErrorCode::kUnavailable:
            return brpc::HTTP_STATUS_SERVICE_UNAVAILABLE;
        case ErrorCode::kTimeout:
            return brpc::HTTP_STATUS_GATEWAY_TIMEOUT;
        case ErrorCode::kInternal:
        default:
            return brpc::HTTP_STATUS_INTERNAL_SERVER_ERROR;
    }
}

void SetHttpStatus(brpc::Controller* cntl, int code)
{
    if (cntl != nullptr && cntl->has_http_request()) {
        cntl->http_response().set_status_code(ErrorCodeToHttpStatus(code));
    }
}

template <typename TResponse>
void WriteResponse(TResponse* response, ErrorCode code, const std::string& message)
{
    response->set_code(static_cast<int>(code));
    response->set_message(message);
}

template <typename TResponse>
void WriteErrorResponse(TResponse* response, brpc::Controller* cntl, ErrorCode code, const std::string& message)
{
    WriteResponse(response, code, message);
    SetHttpStatus(cntl, response->code());
}

void WriteJobAccepted(dcp::v1::JobResponse* response, const std::string& jobId)
{
    response->set_code(0);
    response->set_message("ok");
    response->set_job_id(jobId);
    response->set_status("RUNNING");
}

void WriteValidationError(dcp::v1::JobResponse* response, brpc::Controller* cntl, ErrorCode err,
                          const std::string& algorithm)
{
    std::string message;
    if (err == ErrorCode::kNotFound) {
        message = "no worker supports algorithm: " + algorithm;
    } else if (algorithm.empty()) {
        message = "algorithm is required";
    } else {
        message = "input_payload is required";
    }
    WriteErrorResponse(response, cntl, err, message);
}

// SyncResult：同步作业结果容器。shared_ptr 管理生命周期，回调与等待方可跨线程安全访问。
struct SyncResult
{
    SyncResult()
    {
        bthread_mutex_init(&m_mutex, nullptr);
        bthread_cond_init(&m_cond, nullptr);
    }
    ~SyncResult()
    {
        bthread_mutex_destroy(&m_mutex);
        bthread_cond_destroy(&m_cond);
    }

    // 由回调线程调用：写入结果并唤醒等待方
    void SetResult(JobState state, const dcp::plugin::v1::AlgorithmResult& result, const std::string& message)
    {
        bthread_mutex_lock(&m_mutex);
        m_state = state;
        m_result.CopyFrom(result);
        m_message = message;
        m_ready = true;
        bthread_mutex_unlock(&m_mutex);
        bthread_cond_broadcast(&m_cond);
    }

    // 由等待线程调用：阻塞等待 SetResult，超时返回 false
    bool Wait(int64_t timeoutMs)
    {
        bthread_mutex_lock(&m_mutex);
        // bthread_cond_timedwait → butex_wait 内部使用 gettimeofday()
        // 做时间对比，这里用同一时钟源计算绝对 deadline，避免伪唤醒延长总等待时间。
        int64_t deadlineUs = butil::gettimeofday_us() + timeoutMs * 1000;
        struct timespec abstime = butil::microseconds_to_timespec(deadlineUs);
        while (!m_ready) {
            if (bthread_cond_timedwait(&m_cond, &m_mutex, &abstime) == ETIMEDOUT) {
                bthread_mutex_unlock(&m_mutex);
                return false;
            }
        }
        bthread_mutex_unlock(&m_mutex);
        return true;
    }

    // Wait 返回 true 后安全读取
    JobState GetState() const { return m_state; }
    const dcp::plugin::v1::AlgorithmResult& GetResult() const { return m_result; }
    const std::string& GetMessage() const { return m_message; }

private:
    bthread_mutex_t m_mutex;
    bthread_cond_t m_cond;
    bool m_ready = false;
    JobState m_state = JobState::kRunning;
    dcp::plugin::v1::AlgorithmResult m_result;
    std::string m_message;
};

}  // namespace

// ==================== 构造/析构 ====================

MasterServiceImpl::MasterServiceImpl()
    : m_jobRuntime(std::make_unique<JobRuntime>()), m_jobDispatcher(std::make_unique<JobDispatcher>(m_jobRuntime.get()))
{
}

void MasterServiceImpl::SetExecutor(std::unique_ptr<JobExecutor> executor)
{
    m_jobDispatcher->SetExecutor(std::move(executor));
}

void MasterServiceImpl::SetMaxCompletedJobs(size_t maxJobs)
{
    m_jobRuntime->SetMaxCompletedJobs(maxJobs);
}

bool MasterServiceImpl::EnsureWorkerListFile(const std::string& workerListPath)
{
    if (workerListPath.empty()) {
        return true;
    }
    size_t pos = workerListPath.find_last_of("/\\");
    if (pos != std::string::npos) {
        try {
            std::filesystem::create_directories(workerListPath.substr(0, pos));
        } catch (const std::exception& e) {
            ERRLOG("Failed to create directory for worker list: %s", workerListPath.c_str());
            return false;
        }
    }
    std::ofstream file(workerListPath, std::ios::app);
    if (!file.is_open()) {
        ERRLOG("Failed to create worker list file: %s", workerListPath.c_str());
        return false;
    }
    return true;
}

bool MasterServiceImpl::Init(const MasterInitConfig& config)
{
    if (!EnsureWorkerListFile(config.workersList)) {
        return false;
    }

    m_calculateTimeoutMs = config.calculateTimeoutMs;

    m_workerRegistry = std::make_unique<WorkerRegistry>(config.workersList);
    m_channelManager = std::make_unique<DispatchChannelManager>(
        DispatchChannelOptions{config.channel.connectTimeoutMs, config.channel.timeoutMs, config.channel.maxRetry});

    m_jobRuntime->SetMaxCompletedJobs(static_cast<size_t>(config.maxCompletedJobs));
    m_jobRuntime->SetJobTtlMs(config.jobTtlMs);

    // 根据是否已注入 executor 判断运行模式。
    // Standalone 模式必须在 Init() 之前调用 SetExecutor()，分布式模式在 Init() 内部创建 executor。
    if (m_jobDispatcher->GetExecutor() != nullptr) {
        m_runMode = RunMode::kStandalone;
        INFOLOG("MasterServiceImpl started in STANDALONE mode (local execution, no RPC)");
        return true;
    }

    if (!m_channelManager->InitDefaultChannel(config.workersList, "rr")) {
        ERRLOG("Failed to initialize dispatch channel");
        return false;
    }

    auto rpcExecutor = std::make_unique<RpcJobExecutor>([this](const std::string& algo) -> brpc::Channel* {
        if (!m_channelManager)
            return nullptr;
        return m_channelManager->GetChannelForAlgorithm(algo);
    });
    m_jobDispatcher->SetExecutor(std::move(rpcExecutor));
    m_runMode = RunMode::kDistributed;

    // 启动时全量健康检查：遍历 workers.list 中已注册的 Worker，
    // 探测 /health 并剔除已死亡的端点，防止残留累积影响分发延迟
    VerifyAndCleanDeadWorkers();

    INFOLOG("MasterServiceImpl started in DISTRIBUTED mode (RPC dispatch to Workers)");
    return true;
}

MasterServiceImpl::~MasterServiceImpl()
{
    // 先等待 JobDispatcher 中的 bthread 全部结束，再销毁 Channel 管理器。
    // 注意：bthread 持有来自 m_channelManager 的 raw Channel 指针，
    // 必须在 bthread 退出后才能安全销毁 Channel。
    m_jobDispatcher.reset();
    m_channelManager.reset();
    INFOLOG("MasterServiceImpl stopped");
}

// ==================== 核心业务逻辑 ====================

ErrorCode MasterServiceImpl::ValidateJobRequest(const std::string& algorithm, const std::string& inputPayload)
{
    if (algorithm.empty())
        return ErrorCode::kInvalidArgument;
    if (inputPayload.empty())
        return ErrorCode::kInvalidArgument;

    auto* executor = m_jobDispatcher->GetExecutor();
    if (executor && !executor->HasAlgorithm(algorithm))
        return ErrorCode::kNotFound;

    return ErrorCode::kOk;
}

ErrorCode MasterServiceImpl::DispatchJob(const std::string& algorithm, const std::string& inputPayload,
                                         std::string* jobId)
{
    ErrorCode err = ValidateJobRequest(algorithm, inputPayload);
    if (err != ErrorCode::kOk)
        return err;

    dcp::v1::JobResponse submitResp;
    m_jobRuntime->CreateJob(algorithm, inputPayload, &submitResp);
    if (submitResp.code() != 0) {
        // CreateJob 目前只返回 0（成功），此分支为防御性代码
        return ErrorCode::kInternal;
    }

    *jobId = submitResp.job_id();
    m_jobDispatcher->DispatchAsync(*jobId, algorithm, inputPayload);

    metrics::jobSubmitted << 1;
    metrics::jobRunningCount.set_value(static_cast<int64_t>(m_jobRuntime->GetJobCount()) -
                                       static_cast<int64_t>(m_jobRuntime->GetCompletedJobCount()));

    return ErrorCode::kOk;
}

void MasterServiceImpl::SubmitJob(const std::string& algorithm, const std::string& inputPayload,
                                  dcp::v1::JobResponse* response)
{
    std::string jobId;
    ErrorCode err = DispatchJob(algorithm, inputPayload, &jobId);
    if (err != ErrorCode::kOk) {
        WriteValidationError(response, nullptr, err, algorithm);
        response->set_status("REJECTED");
        return;
    }
    WriteJobAccepted(response, jobId);
}

// ==================== 状态查询（供测试轮询用）====================

bool MasterServiceImpl::IsWorkerRegistered(const std::string& endpoint) const {
    return m_workerRegistry && m_workerRegistry->HasWorker(endpoint);
}

size_t MasterServiceImpl::GetJobCount() const {
    return m_jobRuntime ? m_jobRuntime->GetJobCount() : 0;
}

size_t MasterServiceImpl::GetCompletedJobCount() const {
    return m_jobRuntime ? m_jobRuntime->GetCompletedJobCount() : 0;
}

// ==================== Worker 注册/注销 ====================

void MasterServiceImpl::RegisterWorker(const dcp::v1::RegisterWorkerRequest& request,
                                       dcp::v1::RegisterWorkerResponse* response)
{
    if (request.endpoint().empty()) {
        WriteResponse(response, ErrorCode::kInvalidArgument, "endpoint is required");
        return;
    }

    std::vector<std::string> algorithms;
    algorithms.reserve(request.supported_algorithms_size());
    for (int i = 0; i < request.supported_algorithms_size(); ++i) {
        algorithms.push_back(request.supported_algorithms(i));
    }

    if (!m_workerRegistry->Register(request.endpoint(), algorithms)) {
        WriteResponse(response, ErrorCode::kInvalidArgument, "registration failed (check algorithm names)");
        return;
    }

    response->set_code(0);
    response->set_message("ok");
    response->set_detected_endpoint(request.endpoint());

    metrics::workerCount.set_value(static_cast<int64_t>(m_workerRegistry->GetWorkerCount()));
}

void MasterServiceImpl::UnregisterWorker(const dcp::v1::UnregisterWorkerRequest& request,
                                         dcp::v1::UnregisterWorkerResponse* response)
{
    if (request.endpoint().empty()) {
        WriteResponse(response, ErrorCode::kInvalidArgument, "endpoint is required");
        return;
    }

    if (!m_workerRegistry->Unregister(request.endpoint())) {
        WriteResponse(response, ErrorCode::kNotFound, "worker not found");
        return;
    }

    response->set_code(0);
    response->set_message("ok");
    metrics::workerCount.set_value(static_cast<int64_t>(m_workerRegistry->GetWorkerCount()));
    INFOLOG("Worker unregistered: endpoint=%s", request.endpoint().c_str());
}

// ==================== RPC 接口实现 ====================

void MasterServiceImpl::SubmitJob(google::protobuf::RpcController* controller, const dcp::v1::JobRequest* request,
                                  dcp::v1::JobResponse* response, google::protobuf::Closure* done)
{
    brpc::ClosureGuard doneGuard(done);
    brpc::Controller* cntl = static_cast<brpc::Controller*>(controller);

    std::string jobId;
    ErrorCode err = DispatchJob(request->algorithm(), request->input_payload(), &jobId);
    if (err != ErrorCode::kOk) {
        WriteValidationError(response, cntl, err, request->algorithm());
        return;
    }

    WriteJobAccepted(response, jobId);
}

void MasterServiceImpl::QueryJob(google::protobuf::RpcController* controller, const dcp::v1::QueryJobRequest* request,
                                 dcp::v1::QueryJobResponse* response, google::protobuf::Closure* done)
{
    brpc::ClosureGuard doneGuard(done);
    brpc::Controller* cntl = static_cast<brpc::Controller*>(controller);

    std::string jobId = request->job_id();
    if (jobId.empty() && cntl != nullptr && cntl->has_http_request()) {
        const std::string* q = cntl->http_request().uri().GetQuery("job_id");
        if (q != nullptr && !q->empty()) {
            jobId = *q;
        }
    }

    if (jobId.empty()) {
        WriteResponse(response, ErrorCode::kInvalidArgument, "job_id is required");
    } else {
        m_jobRuntime->QueryJob(jobId, response);
    }

    if (response->code() != 0) {
        SetHttpStatus(cntl, response->code());
    }
}

void MasterServiceImpl::Calculate(google::protobuf::RpcController* controller, const dcp::v1::JobRequest* request,
                                  dcp::v1::JobResponse* response, google::protobuf::Closure* done)
{
    brpc::ClosureGuard doneGuard(done);
    brpc::Controller* cntl = static_cast<brpc::Controller*>(controller);

    ErrorCode validationErr = ValidateJobRequest(request->algorithm(), request->input_payload());
    if (validationErr != ErrorCode::kOk) {
        WriteValidationError(response, cntl, validationErr, request->algorithm());
        return;
    }

    std::string jobId;
    auto syncResult = std::make_shared<SyncResult>();

    m_jobRuntime->CreateJobSync(
        request->algorithm(), request->input_payload(), &jobId,
        [syncResult](JobState state, const dcp::plugin::v1::AlgorithmResult& result, const std::string& message) {
            syncResult->SetResult(state, result, message);
        });

    m_jobDispatcher->DispatchAsync(jobId, request->algorithm(), request->input_payload());

    metrics::jobSubmitted << 1;
    metrics::jobRunningCount.set_value(static_cast<int64_t>(m_jobRuntime->GetJobCount()) -
                                       static_cast<int64_t>(m_jobRuntime->GetCompletedJobCount()));

    bool completed = syncResult->Wait(m_calculateTimeoutMs);

    if (!completed) {
        WriteResponse(response, ErrorCode::kTimeout, "calculate timeout");
        response->set_job_id(jobId);
        response->set_status("TIMEOUT");
    } else {
        response->set_code(0);
        response->set_message(syncResult->GetMessage());
        response->set_job_id(jobId);
        response->set_status(JobStateToString(syncResult->GetState()));
        if (syncResult->GetState() == JobState::kSuccess) {
            response->mutable_result()->CopyFrom(syncResult->GetResult());
        }
    }

    if (response->code() != 0) {
        SetHttpStatus(cntl, response->code());
    }
}

void MasterServiceImpl::RegisterWorker(google::protobuf::RpcController* controller,
                                       const dcp::v1::RegisterWorkerRequest* request,
                                       dcp::v1::RegisterWorkerResponse* response, google::protobuf::Closure* done)
{
    (void)controller;
    brpc::ClosureGuard doneGuard(done);
    RegisterWorker(*request, response);
}

void MasterServiceImpl::UnregisterWorker(google::protobuf::RpcController* controller,
                                         const dcp::v1::UnregisterWorkerRequest* request,
                                         dcp::v1::UnregisterWorkerResponse* response, google::protobuf::Closure* done)
{
    (void)controller;
    brpc::ClosureGuard doneGuard(done);
    UnregisterWorker(*request, response);
}

void MasterServiceImpl::ListAlgorithms(google::protobuf::RpcController* controller,
                                       const dcp::v1::ListAlgorithmsRequest* /*request*/,
                                       dcp::v1::ListAlgorithmsResponse* response, google::protobuf::Closure* done)
{
    (void)controller;
    brpc::ClosureGuard doneGuard(done);

    response->set_code(0);
    response->set_message("ok");

    auto* executor = m_jobDispatcher->GetExecutor();
    auto executorAlgorithms = executor ? executor->ListAlgorithms() : std::vector<std::string>{};
    if (!executorAlgorithms.empty()) {
        for (const auto& name : executorAlgorithms) {
            auto* info = response->add_algorithms();
            info->set_name(name);
            info->set_worker_count(1);
        }
    } else {
        auto algorithms = m_workerRegistry->ListAlgorithms();
        for (const auto& pair : algorithms) {
            auto* info = response->add_algorithms();
            info->set_name(pair.first);
            info->set_worker_count(pair.second);
        }
    }
}

// ========== 插件管理 ==========

void MasterServiceImpl::LoadPlugin(google::protobuf::RpcController* controller,
                                   const dcp::v1::LoadPluginRequest* request, dcp::v1::LoadPluginResponse* response,
                                   google::protobuf::Closure* done)
{
    brpc::ClosureGuard doneGuard(done);
    brpc::Controller* cntl = static_cast<brpc::Controller*>(controller);

    const std::string& zipPath = request->plugin_zip_path();
    if (zipPath.empty()) {
        WriteErrorResponse(response, cntl, ErrorCode::kInvalidArgument, "plugin_zip_path is required");
        return;
    }

    // 解压并准备插件目录
    auto extractResult = ExtractAndPreparePlugin(zipPath);
    if (!extractResult.ok) {
        WriteErrorResponse(response, cntl, ErrorCode::kInvalidArgument, extractResult.error);
        return;
    }

    // 加载插件
    if (m_runMode == RunMode::kStandalone && m_pluginRuntime != nullptr) {
        PluginInfo loadedInfo;
        if (!m_pluginRuntime->LoadPlugin(extractResult.extractedDir, &loadedInfo)) {
            WriteErrorResponse(response, cntl, ErrorCode::kConflict,
                               "failed to load plugin (already loaded or incompatible)");
            return;
        }
        response->set_plugin_id(loadedInfo.pluginId);
        for (const auto& algo : loadedInfo.algorithms) {
            response->add_algorithms(algo);
        }
    } else {
        // TODO(分布式插件加载):
        //   当前仅支持 Standalone 模式。分布式模式下 Master 与 Worker 不在同一台机器，
        //   需要以下改动才能支持运行时插件分发（后续迭代）：
        //
        //   1. scheduler.proto — LoadPluginRequest 新增 bytes plugin_zip_data 字段
        //      Master 接收客户端上传后，通过 RPC 广播 zip 原始字节到各 Worker
        //
        //   2. Master — BroadcastLoadPluginToWorkers():
        //      遍历 WorkerRegistry::GetWorkerEndpoints() 所有在线 Worker，
        //      逐个发送 LoadPlugin RPC（超时 30s），携带 plugin_zip_data
        //
        //   3. Worker — WorkerServiceImpl::LoadPlugin() 扩展:
        //      接收 plugin_zip_data → 写临时文件(mkstemp) →
        //      ExtractAndPreparePlugin() 解压到本地 plugin_dir →
        //      PluginRuntimeManager::LoadPlugin() → posix_spawn + Handshake
        //      成功后触发 m_onPluginsChanged → RegisterWorker 重注册
        //
        //   4. UnloadPlugin 同理：Master 广播 UnloadPlugin RPC 到所有 Worker，
        //      Worker 端 PluginRuntimeManager::UnloadPlugin() 停止进程并清理索引
        //
        //   5. 新增 Worker 加入时，Master 需检查其算法列表是否与已有插件一致，
        //      缺失则主动下发（后续迭代）
        //
        //   6. Worker 端同样支持 --plugin_zip_dir 启动扫描（与 Standalone 一致，已实现）
        WriteErrorResponse(response, cntl, ErrorCode::kInternal, "distributed plugin loading not yet implemented");
        return;
    }
    WriteResponse(response, ErrorCode::kOk, "ok");
}

void MasterServiceImpl::UnloadPlugin(google::protobuf::RpcController* controller,
                                     const dcp::v1::UnloadPluginRequest* request,
                                     dcp::v1::UnloadPluginResponse* response, google::protobuf::Closure* done)
{
    brpc::ClosureGuard doneGuard(done);
    brpc::Controller* cntl = static_cast<brpc::Controller*>(controller);

    const std::string& pluginId = request->plugin_id();
    if (pluginId.empty()) {
        WriteErrorResponse(response, cntl, ErrorCode::kInvalidArgument, "plugin_id is required");
        return;
    }

    if (m_runMode == RunMode::kStandalone && m_pluginRuntime != nullptr) {
        if (!m_pluginRuntime->UnloadPlugin(pluginId)) {
            WriteErrorResponse(response, cntl, ErrorCode::kNotFound, "plugin not found: " + pluginId);
            return;
        }
    } else {
        // TODO(分布式插件卸载):
        //   与 LoadPlugin 同理。Master 需 BroadcastUnloadPluginToWorkers():
        //   遍历 WorkerRegistry::GetWorkerEndpoints() 所有在线 Worker，
        //   逐个发送 UnloadPlugin RPC，Worker 端 PluginRuntimeManager::UnloadPlugin()
        //   停止进程 → 清理 m_algorithmIndex → 触发 m_onPluginsChanged 重注册
        WriteErrorResponse(response, cntl, ErrorCode::kInternal, "distributed plugin unloading not yet implemented");
        return;
    }

    WriteResponse(response, ErrorCode::kOk, "ok");
}

void MasterServiceImpl::ListPlugins(google::protobuf::RpcController* controller,
                                    const dcp::v1::ListPluginsRequest* /*request*/,
                                    dcp::v1::ListPluginsResponse* response, google::protobuf::Closure* done)
{
    (void)controller;
    brpc::ClosureGuard doneGuard(done);

    response->set_code(0);
    response->set_message("ok");

    if (m_runMode == RunMode::kStandalone && m_pluginRuntime != nullptr) {
        auto pluginInfos = m_pluginRuntime->ListLoadedPlugins();
        for (const auto& info : pluginInfos) {
            auto* pbInfo = response->add_plugins();
            pbInfo->set_plugin_id(info.pluginId);
            pbInfo->set_plugin_version(info.pluginVersion);
            pbInfo->set_display_name(info.displayName);
            for (const auto& algo : info.algorithms) {
                pbInfo->add_algorithms(algo);
            }
        }
    }
    // 分布式模式：通过 WorkerRegistry 已有算法列表，暂不额外查询
}

// ==================== 启动时健康检查清理 ====================

bool MasterServiceImpl::ProbeHealth(const std::string& endpoint)
{
    brpc::Channel channel;
    brpc::ChannelOptions options;
    options.protocol = "http";
    options.connection_type = brpc::CONNECTION_TYPE_SHORT;
    options.connect_timeout_ms = 1000;
    options.timeout_ms = 1000;

    if (channel.Init(endpoint.c_str(), &options) != 0) {
        return false;
    }

    brpc::Controller cntl;
    cntl.http_request().uri() = "/health";
    cntl.set_timeout_ms(1000);
    channel.CallMethod(nullptr, &cntl, nullptr, nullptr, nullptr);

    return !cntl.Failed() && cntl.http_response().status_code() == brpc::HTTP_STATUS_OK;
}

void MasterServiceImpl::VerifyAndCleanDeadWorkers()
{
    if (!m_workerRegistry) return;

    auto endpoints = m_workerRegistry->GetRegisteredEndpoints();
    if (endpoints.empty()) return;

    int cleanedCount = 0;
    for (const auto& ep : endpoints) {
        if (!ProbeHealth(ep)) {
            WARNLOG("Startup health check failed for %s, removing from registry", ep.c_str());
            m_workerRegistry->Unregister(ep);
            cleanedCount++;
        }
    }

    if (cleanedCount > 0) {
        INFOLOG("Startup health check: cleaned %d dead worker(s) from registry", cleanedCount);
    }
}

}  // namespace dcp
