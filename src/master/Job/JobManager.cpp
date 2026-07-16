/**
 * @file JobManager.cpp
 * @brief Master 作业管理模块实现
 *
 * 核心业务委托：
 * - 作业分发 → JobDispatcher
 * - 作业状态 → JobRuntime
 */

#include "JobManager.h"

#include <memory>
#include <unordered_set>

#include <bthread/bthread.h>
#include <butil/time.h>

#include "Job/JobModel.h"
#include "Log/Log.h"
#include "Observability/PluginMetrics.h"
#include "Scheduler/RemoteJobExecutor.h"
#include "plugin_runtime.pb.h"

namespace dcp {

namespace {

template <typename TResponse>
void WriteResponse(TResponse* response, ErrorCode code, const std::string& message)
{
    response->set_code(static_cast<int>(code));
    response->set_message(message);
}

void WriteJobAccepted(dcp::v1::JobResponse* response, const std::string& jobId)
{
    response->set_code(0);
    response->set_message("ok");
    response->set_job_id(jobId);
    response->set_status("RUNNING");
}

void WriteValidationError(dcp::v1::JobResponse* response, ErrorCode err)
{
    std::string message;
    if (err == ErrorCode::kNotFound) {
        message = "插件路由目标不存在";
    } else if (err == ErrorCode::kConflict) {
        message = "catalog id 对应多个插件，禁止随机路由";
    } else {
        message = "缺少插件路由目标或输入参数";
    }
    WriteResponse(response, err, message);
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

JobManager::JobManager()
    : m_jobRuntime(std::make_unique<JobRuntime>()),
      m_workerDirectory(std::make_unique<WorkerDirectory>()),
      m_jobDispatcher(std::make_unique<JobDispatcher>(m_jobRuntime.get()))
{
}

void JobManager::SetExecutor(std::shared_ptr<JobExecutor> executor)
{
    m_jobDispatcher->SetExecutor(std::move(executor));
}

void JobManager::SetMaxCompletedJobs(size_t maxJobs)
{
    m_jobRuntime->SetMaxCompletedJobs(maxJobs);
}

bool JobManager::Init(const MasterInitConfig& config)
{
    m_calculateTimeoutMs = config.calculateTimeoutMs;
    m_workerChannelPool = std::make_unique<WorkerChannelPool>(
        WorkerChannelOptions{config.channel.connectTimeoutMs, config.channel.timeoutMs, config.channel.maxRetry});

    m_jobRuntime->SetMaxCompletedJobs(static_cast<size_t>(config.maxCompletedJobs));
    m_jobRuntime->SetJobTtlMs(config.jobTtlMs);

    // 根据是否已注入 executor 判断运行模式。
    // Standalone 模式必须在 Init() 之前调用 SetExecutor()，分布式模式在 Init() 内部创建 executor。
    if (m_jobDispatcher->GetExecutor() != nullptr) {
        m_runMode = RunMode::kStandalone;
        INFOLOG("已以单机模式启动（本地执行，无 RPC）");
        return true;
    }

    auto rpcExecutor = std::make_shared<RemoteJobExecutor>(
        [this](const std::string& pluginId,
               const std::vector<std::string>& excludedEndpoints) -> std::optional<RemoteWorkerTarget> {
            if (!m_workerChannelPool || !m_workerDirectory) {
                return std::nullopt;
            }
            const std::unordered_set<std::string> excluded(excludedEndpoints.begin(), excludedEndpoints.end());
            const auto target = m_workerDirectory->Select(pluginId, excluded);
            if (!target.has_value()) {
                return std::nullopt;
            }
            brpc::Channel* channel = m_workerChannelPool->GetChannel(target->endpoint);
            if (channel == nullptr) {
                return std::nullopt;
            }
            return RemoteWorkerTarget{target->endpoint, channel};
        },
        [this]() { return m_workerDirectory ? m_workerDirectory->ListPlugins() : std::vector<dcp::v1::PluginInfo>{}; },
        config.dispatchMaxRetries);
    m_jobDispatcher->SetExecutor(std::move(rpcExecutor));
    m_runMode = RunMode::kDistributed;

    INFOLOG("已以分布式模式启动（通过 RPC 分发到 Worker）");
    return true;
}

JobManager::~JobManager()
{
    // 先等待 JobDispatcher 中的 bthread 全部结束，再销毁 Channel 管理器。
    // 注意：bthread 持有来自 m_workerChannelPool 的 raw Channel 指针，
    // 必须在 bthread 退出后才能安全销毁 Channel。
    m_jobDispatcher.reset();
    m_workerChannelPool.reset();
    INFOLOG("作业管理模块已停止");
}

// ==================== 核心业务逻辑 ====================

ErrorCode JobManager::ValidateJobRequest(int id, const std::string& pluginId, const std::string& inputPayload)
{
    if (id < 0 && pluginId.empty())
        return ErrorCode::kInvalidArgument;
    if (inputPayload.empty())
        return ErrorCode::kInvalidArgument;

    return ErrorCode::kOk;
}

JobManager::PluginRouteResolution JobManager::ResolvePluginId(int id, const std::string& pluginId) const
{
    // plugin_id 已提供则直接返回
    if (!pluginId.empty()) {
        return {ErrorCode::kOk, pluginId};
    }

    // id < 0 表示未指定，无需解析
    if (id < 0) {
        return {ErrorCode::kInvalidArgument, ""};
    }

    if (!IsLocalMode() && m_workerDirectory) {
        const CatalogResolution resolution = m_workerDirectory->ResolveCatalogId(id);
        if (resolution.status == CatalogResolution::Status::kResolved) {
            return {ErrorCode::kOk, resolution.pluginId};
        }
        if (resolution.status == CatalogResolution::Status::kConflict) {
            PluginMetrics::Instance().RecordCatalogConflict();
            return {ErrorCode::kConflict, ""};
        }
    }

    // 从 executor 插件信息解析 id -> plugin_id（standalone 查 SQLite；distributed 调 GetPluginsInfo RPC）
    auto* executor = m_jobDispatcher->GetExecutor();
    if (!executor) {
        return {ErrorCode::kNotFound, ""};
    }

    auto plugins = executor->GetPluginsInfo();
    std::string resolvedPluginId;
    for (const auto& plugin : plugins) {
        if (plugin.catalog_id() != id) {
            continue;
        }
        if (resolvedPluginId.empty()) {
            resolvedPluginId = plugin.plugin_id();
        } else if (resolvedPluginId != plugin.plugin_id()) {
            PluginMetrics::Instance().RecordCatalogConflict();
            return {ErrorCode::kConflict, ""};
        }
    }
    if (resolvedPluginId.empty()) {
        return {ErrorCode::kNotFound, ""};
    }
    return {ErrorCode::kOk, resolvedPluginId};
}

ErrorCode JobManager::DispatchJob(int id, const std::string& pluginId, const std::string& inputPayload,
                                  std::string* jobId)
{
    ErrorCode err = ValidateJobRequest(id, pluginId, inputPayload);
    if (err != ErrorCode::kOk)
        return err;

    // id → plugin_id 解析（二选一路由）
    PluginRouteResolution routeResolution = ResolvePluginId(id, pluginId);
    if (routeResolution.code != ErrorCode::kOk) {
        return routeResolution.code;
    }
    const std::string& resolvedPluginId = routeResolution.pluginId;

    dcp::v1::JobResponse submitResp;
    m_jobRuntime->CreateJob(inputPayload, &submitResp);
    if (submitResp.code() != 0) {
        // CreateJob 目前只返回 0（成功），此分支为防御性代码
        return ErrorCode::kInternal;
    }

    *jobId = submitResp.job_id();
    m_jobDispatcher->DispatchAsync(*jobId, inputPayload, id, resolvedPluginId);

    INFOLOG("job=%s id=%d plugin_id=%s resolved=%s payload_len=%zu", jobId->c_str(), id, pluginId.c_str(),
            resolvedPluginId.c_str(), inputPayload.size());

    return ErrorCode::kOk;
}

void JobManager::SubmitJob(int id, const std::string& pluginId, const std::string& inputPayload,
                           dcp::v1::JobResponse* response)
{
    std::string jobId;
    ErrorCode err = DispatchJob(id, pluginId, inputPayload, &jobId);
    if (err != ErrorCode::kOk) {
        WriteValidationError(response, err);
        response->set_status("REJECTED");
        return;
    }
    WriteJobAccepted(response, jobId);
}

// ==================== 状态查询（供测试轮询用）====================

bool JobManager::IsWorkerRegistered(const std::string& endpoint) const
{
    return m_workerDirectory && m_workerDirectory->HasWorker(endpoint);
}

size_t JobManager::GetJobCount() const
{
    return m_jobRuntime ? m_jobRuntime->GetJobCount() : 0;
}

size_t JobManager::GetCompletedJobCount() const
{
    return m_jobRuntime ? m_jobRuntime->GetCompletedJobCount() : 0;
}

WorkerDirectory& JobManager::GetWorkerDirectory()
{
    return *m_workerDirectory;
}

void JobManager::QueryJob(const std::string& jobId, dcp::v1::QueryJobResponse* response)
{
    if (jobId.empty()) {
        WriteResponse(response, ErrorCode::kInvalidArgument, "缺少 job_id");
        return;
    }
    m_jobRuntime->QueryJob(jobId, response);
}

void JobManager::Calculate(int id, const std::string& pluginId, const std::string& inputPayload,
                           dcp::v1::JobResponse* response)
{
    ErrorCode validationErr = ValidateJobRequest(id, pluginId, inputPayload);
    if (validationErr != ErrorCode::kOk) {
        WARNLOG("作业校验失败：id=%d plugin_id=%s error=%d", id, pluginId.c_str(), static_cast<int>(validationErr));
        WriteValidationError(response, validationErr);
        return;
    }

    // id → plugin_id 解析（二选一路由）
    PluginRouteResolution routeResolution = ResolvePluginId(id, pluginId);
    if (routeResolution.code != ErrorCode::kOk) {
        WriteValidationError(response, routeResolution.code);
        return;
    }
    const std::string& resolvedPluginId = routeResolution.pluginId;
    INFOLOG("同步作业入口：id=%d plugin_id=%s resolved=%s payload_len=%zu", id, pluginId.c_str(),
            resolvedPluginId.c_str(), inputPayload.size());

    std::string jobId;
    auto syncResult = std::make_shared<SyncResult>();

    m_jobRuntime->CreateJobSync(
        inputPayload, &jobId,
        [syncResult](JobState state, const dcp::plugin::v1::AlgorithmResult& result, const std::string& message) {
            syncResult->SetResult(state, result, message);
        });

    m_jobDispatcher->DispatchAsync(jobId, inputPayload, id, resolvedPluginId);

    bool completed = syncResult->Wait(m_calculateTimeoutMs);

    if (!completed) {
        PluginMetrics::Instance().RecordExecutionTimeout();
        WARNLOG("同步作业等待超时：job=%s id=%d plugin_id=%s timeout_ms=%d", jobId.c_str(), id, pluginId.c_str(),
                m_calculateTimeoutMs);
        WriteResponse(response, ErrorCode::kTimeout, "同步计算超时");
        response->set_job_id(jobId);
        response->set_status("TIMEOUT");
    } else {
        response->set_code(0);
        response->set_message(syncResult->GetMessage());
        response->set_job_id(jobId);
        response->set_status(JobStateToString(syncResult->GetState()));
        if (syncResult->GetState() == JobState::kSuccess) {
            response->mutable_result()->CopyFrom(syncResult->GetResult().result());
        }
    }
}

void JobManager::ListAlgorithms(dcp::v1::ListAlgorithmsResponse* response) const
{
    response->set_code(0);
    response->set_message("ok");

    if (IsLocalMode()) {
        // Standalone：算法来自同进程 WorkerComponent（插件注册表），无远程 Worker 上报
        auto* executor = m_jobDispatcher->GetExecutor();
        auto algorithms = executor ? executor->ListAlgorithms() : std::vector<std::string>{};
        for (const auto& name : algorithms) {
            auto* info = response->add_algorithms();
            info->set_name(name);
            info->set_worker_count(1);
        }
    } else {
        // Distributed：算法仅由有效 Worker 插件快照聚合。
        auto algorithms = m_workerDirectory->ListAlgorithms();
        for (const auto& pair : algorithms) {
            auto* info = response->add_algorithms();
            info->set_name(pair.first);
            info->set_worker_count(pair.second);
        }
    }
}

void JobManager::ListModels(dcp::v1::ListModelsResponse* response) const
{
    response->set_code(0);
    response->set_message("ok");

    if (IsLocalMode()) {
        auto* executor = m_jobDispatcher->GetExecutor();
        const auto plugins = executor ? executor->GetPluginsInfo() : std::vector<dcp::v1::PluginInfo>{};
        for (const auto& plugin : plugins) {
            auto* info = response->add_models();
            info->set_plugin_id(plugin.plugin_id());
            info->set_id(plugin.catalog_id());
            info->set_model_info(plugin.model_info());
        }
    } else {
        for (const auto& plugin : m_workerDirectory->ListPlugins()) {
            auto* info = response->add_models();
            info->set_plugin_id(plugin.plugin_id());
            info->set_id(plugin.catalog_id());
            info->set_model_info(plugin.model_info());
        }
    }
}

}  // namespace dcp
