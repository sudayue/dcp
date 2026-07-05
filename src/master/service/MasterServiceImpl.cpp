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
#include "PayloadNormalizer.h"
#include "utils/log.h"
#include "Metrics.h"
#include "plugin_runtime.pb.h"
#include <brpc/json2pb/json_to_pb.h>
#include "utils/HttpJsonHelper.h"

namespace fs = std::filesystem;

namespace dcp {

// ==================== Worker 残留清理 — 场景覆盖分析 ====================
//
// 当前已覆盖的场景：
//   正常退出 (SIGTERM/SIGINT)   → WorkerApp::Stop() 显式调 Unregister       ✅
//   异常退出 (栈展开/未捕获异常)  → ~WorkerApp() 析构兜底 Stop() → Unregister ✅
//   Master 冷启动               → VerifyAndCleanDeadWorkers() 全量 /health   ✅
//
// Worker 侧不可能覆盖的场景（信号机制限制）：
//   SIGKILL (kill -9)   → 内核直接终止进程，用户态代码 100% 无法执行  ❌
//   OOM Killer          → 内核发 SIGKILL，同上                        ❌
//   网络分区             → Worker 进程存活，但 Master 不可达             ❌
//   宿主机断电/崩溃       → 无人能调 Unregister                          ❌
//
// 以上场景只能从 Master 侧解决：
//
// TODO(方案二): 定期健康检查驱逐（HealthCheckRoutine）
//   Master 侧主动探测，不依赖 Worker 配合，覆盖 SIGKILL / OOM / 网络分区。
//   配置项：healthCheckIntervalMs(30000) / healthCheckMaxFailures(3)
//
// TODO(方案三): TTL 租约驱逐
//   Worker 主动续租，Master 被动清理过期者，精度高于被动健康检查。
//   协议变更：scheduler.proto 的 RegisterWorkerRequest 新增 lease_ttl_ms 字段
//   优势：Worker 主动声明存活，漂移检测更及时
//   风险：TTL 过长清理慢、过短误杀活跃 Worker；Master 与 Worker 需同步升级

// kRestfulMapping 已移至 common/config/AppConfig.h，供 Master/Standalone 共用。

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

// ==================== HTTP Body 手动解析辅助 ====================

/**
 * @brief 从 brpc Controller 中提取 HTTP body 并解析为 protobuf
 *
 * allow_http_body_to_pb = false 时，HTTP body 保留在 cntl->request_attachment() 中，
 * 需要先调用 NormalizeInputPayload 规范化 input_payload（object/array → string），
 * 再由 json2pb 手动解析。
 *
 * @param cntl    brpc Controller
 * @param request 输出参数，解析后的 protobuf 消息
 * @return true 解析成功（或非 HTTP 请求直接通过），false 解析失败
 */
template <typename TRequest>
bool ParseHttpRequestBody(brpc::Controller* cntl, TRequest* request)
{
    if (cntl == nullptr || !cntl->has_http_request()) {
        return true;  // RPC 协议，request 已由 brpc 自动解析
    }

    butil::IOBuf attachment = cntl->request_attachment();
    std::string rawBody = attachment.to_string();
    if (rawBody.empty()) {
        return true;  // GET 请求无 body
    }

    std::string normalized = NormalizeInputPayload(rawBody);
    std::string error;
    if (!json2pb::JsonToProtoMessage(normalized, request, &error)) {
        WARNLOG("HTTP body parse failed: %s", error.c_str());
        return false;
    }
    INFOLOG("ParseHttpRequestBody: raw_len=%zu normalized_len=%zu",
            rawBody.size(), normalized.size());
    return true;
}

// ==================== 构造/析构 ====================

MasterServiceImpl::MasterServiceImpl()
    : m_jobRuntime(std::make_unique<JobRuntime>()), m_jobDispatcher(std::make_unique<JobDispatcher>(m_jobRuntime.get()))
{
}

void MasterServiceImpl::SetExecutor(std::shared_ptr<JobExecutor> executor)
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
            fs::create_directories(workerListPath.substr(0, pos));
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

    auto rpcExecutor = std::make_shared<RpcJobExecutor>([this]() -> brpc::Channel* {
        if (!m_channelManager)
            return nullptr;
        return m_channelManager->GetChannel();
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

ErrorCode MasterServiceImpl::ValidateJobRequest(int id, const std::string& pluginId,
                                              const std::string& inputPayload)
{
    if (id < 0 && pluginId.empty())
        return ErrorCode::kInvalidArgument;
    if (inputPayload.empty())
        return ErrorCode::kInvalidArgument;

    return ErrorCode::kOk;
}

std::string MasterServiceImpl::ResolvePluginId(int id, const std::string& pluginId) const
{
    // plugin_id 已提供则直接返回
    if (!pluginId.empty())
        return pluginId;

    // id < 0 表示未指定，无需解析
    if (id < 0)
        return "";

    // 尝试从 executor 元数据解析 id → plugin_id（standalone 模式可用；distributed 模式 TODO）
    auto* executor = m_jobDispatcher->GetExecutor();
    if (!executor)
        return "";

    auto metas = executor->ListPluginMetas();
    for (const auto& meta : metas) {
        if (meta.id == id)
            return meta.pluginId;
    }
    return "";
}

ErrorCode MasterServiceImpl::DispatchJob(int id, const std::string& pluginId,
                                         const std::string& inputPayload,
                                         std::string* jobId)
{
    ErrorCode err = ValidateJobRequest(id, pluginId, inputPayload);
    if (err != ErrorCode::kOk)
        return err;

    // id → plugin_id 解析（二选一路由）
    std::string resolvedPluginId = ResolvePluginId(id, pluginId);

    dcp::v1::JobResponse submitResp;
    m_jobRuntime->CreateJob(inputPayload, &submitResp);
    if (submitResp.code() != 0) {
        // CreateJob 目前只返回 0（成功），此分支为防御性代码
        return ErrorCode::kInternal;
    }

    *jobId = submitResp.job_id();
    m_jobDispatcher->DispatchAsync(*jobId, inputPayload, id, resolvedPluginId);

    INFOLOG("Master dispatch: job=%s id=%d plugin_id=%s resolved=%s payload_len=%zu",
            jobId->c_str(), id, pluginId.c_str(), resolvedPluginId.c_str(), inputPayload.size());

    metrics::jobSubmitted << 1;
    metrics::jobRunningCount.set_value(static_cast<int64_t>(m_jobRuntime->GetJobCount()) -
                                       static_cast<int64_t>(m_jobRuntime->GetCompletedJobCount()));

    return ErrorCode::kOk;
}

void MasterServiceImpl::SubmitJob(int id, const std::string& pluginId,
                                  const std::string& inputPayload,
                                  dcp::v1::JobResponse* response)
{
    std::string jobId;
    ErrorCode err = DispatchJob(id, pluginId, inputPayload, &jobId);
    if (err != ErrorCode::kOk) {
        WriteValidationError(response, nullptr, err, "");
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

    // 模型 B：插件在 Worker 启动后自注册，启动时 supported_algorithms 为空；
    // 算法列表随后由 UpdateWorkerAlgorithms 上报，此处仅登记 endpoint。
    if (!m_workerRegistry->Register(request.endpoint())) {
        WriteResponse(response, ErrorCode::kInvalidArgument, "registration failed");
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

void MasterServiceImpl::UpdateWorkerAlgorithms(const dcp::v1::UpdateWorkerAlgorithmsRequest& request,
                                               dcp::v1::UpdateWorkerAlgorithmsResponse* response)
{
    if (request.endpoint().empty()) {
        WriteResponse(response, ErrorCode::kInvalidArgument, "endpoint is required");
        return;
    }

    std::vector<std::string> algorithms;
    algorithms.reserve(request.algorithms_size());
    for (int i = 0; i < request.algorithms_size(); ++i) {
        algorithms.push_back(request.algorithms(i));
    }

    m_workerRegistry->UpdateAlgorithms(request.endpoint(), algorithms);

    response->set_code(0);
    response->set_message("ok");
    INFOLOG("Worker algorithms updated: endpoint=%s, count=%d",
            request.endpoint().c_str(), static_cast<int>(algorithms.size()));
}

// ==================== RPC 接口实现 ====================

void MasterServiceImpl::SubmitJob(google::protobuf::RpcController* controller, const dcp::v1::JobRequest* request,
                                  dcp::v1::JobResponse* response, google::protobuf::Closure* done)
{
    brpc::ClosureGuard doneGuard(done);
    brpc::Controller* cntl = static_cast<brpc::Controller*>(controller);

    // HTTP 模式：allow_http_body_to_pb = false，从 attachment 读取原始 body 并规范化 + 手动解析
    // RPC 模式：request 已由 brpc 自动解析，直接使用
    const bool isHttp = (cntl != nullptr && cntl->has_http_request());
    dcp::v1::JobRequest parsedRequest;
    if (isHttp) {
        if (!ParseHttpRequestBody(cntl, &parsedRequest)) {
            WriteErrorResponse(response, cntl, ErrorCode::kInvalidArgument, "invalid JSON body");
            return;
        }
    }
    const dcp::v1::JobRequest& req = isHttp ? parsedRequest : *request;

    INFOLOG("SubmitJob entry: id=%d plugin_id=%s payload_len=%zu",
            req.id(), req.plugin_id().c_str(), req.input_payload().size());

    std::string jobId;
    ErrorCode err = DispatchJob(req.id(), req.plugin_id(), req.input_payload(), &jobId);
    if (err != ErrorCode::kOk) {
        WARNLOG("SubmitJob validation failed: id=%d plugin_id=%s, error=%d",
                req.id(), req.plugin_id().c_str(), static_cast<int>(err));
        WriteValidationError(response, cntl, err, "");
        return;
    }

    WriteJobAccepted(response, jobId);
}

void MasterServiceImpl::QueryJob(google::protobuf::RpcController* controller, const dcp::v1::QueryJobRequest* request,
                                 dcp::v1::QueryJobResponse* response, google::protobuf::Closure* done)
{
    brpc::ClosureGuard doneGuard(done);
    brpc::Controller* cntl = static_cast<brpc::Controller*>(controller);

    // HTTP 模式：allow_http_body_to_pb = false，需要手动解析 body
    const bool isHttp = (cntl != nullptr && cntl->has_http_request());
    dcp::v1::QueryJobRequest parsedRequest;
    if (isHttp) {
        if (!ParseHttpRequestBody(cntl, &parsedRequest)) {
            WriteResponse(response, ErrorCode::kInvalidArgument, "invalid JSON body");
            return;
        }
    }
    const dcp::v1::QueryJobRequest& req = isHttp ? parsedRequest : *request;

    std::string jobId = req.job_id();
    // GET 请求：从 query string 中读取 job_id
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

    // proto string 字段按 proto3 JSON 规范会被序列化为 "值"（带引号转义），
    // 此处将 result 字段的内容从 JSON 字符串重新解析为原生 JSON 对象/数组。
    // 例如 result="{\"freq\":100}" → result={"freq":100}
    WriteHttpJsonResponse(cntl, *response, {"result"});
}

void MasterServiceImpl::QueryJob(const std::string& jobId, dcp::v1::QueryJobResponse* response) {
    m_jobRuntime->QueryJob(jobId, response);
}

void MasterServiceImpl::Calculate(google::protobuf::RpcController* controller, const dcp::v1::JobRequest* request,
                                  dcp::v1::JobResponse* response, google::protobuf::Closure* done)
{
    brpc::ClosureGuard doneGuard(done);
    brpc::Controller* cntl = static_cast<brpc::Controller*>(controller);

    // HTTP 模式：allow_http_body_to_pb = false，从 attachment 读取原始 body 并规范化 + 手动解析
    dcp::v1::JobRequest parsedRequest;
    if (!ParseHttpRequestBody(cntl, &parsedRequest)) {
        WriteErrorResponse(response, cntl, ErrorCode::kInvalidArgument, "invalid JSON body");
        return;
    }
    const dcp::v1::JobRequest& req = cntl->has_http_request() ? parsedRequest : *request;

    ErrorCode validationErr = ValidateJobRequest(req.id(), req.plugin_id(), req.input_payload());
    if (validationErr != ErrorCode::kOk) {
        WARNLOG("Calculate validation failed: id=%d plugin_id=%s, error=%d",
                req.id(), req.plugin_id().c_str(), static_cast<int>(validationErr));
        WriteValidationError(response, cntl, validationErr, "");
        return;
    }

    // id → plugin_id 解析（二选一路由）
    std::string resolvedPluginId = ResolvePluginId(req.id(), req.plugin_id());
    INFOLOG("Calculate entry: id=%d plugin_id=%s resolved=%s payload_len=%zu",
            req.id(), req.plugin_id().c_str(),
            resolvedPluginId.c_str(), req.input_payload().size());

    std::string jobId;
    auto syncResult = std::make_shared<SyncResult>();

    m_jobRuntime->CreateJobSync(
        req.input_payload(), &jobId,
        [syncResult](JobState state, const dcp::plugin::v1::AlgorithmResult& result, const std::string& message) {
            syncResult->SetResult(state, result, message);
        });

    m_jobDispatcher->DispatchAsync(jobId, req.input_payload(),
                                   req.id(), resolvedPluginId);

    metrics::jobSubmitted << 1;
    metrics::jobRunningCount.set_value(static_cast<int64_t>(m_jobRuntime->GetJobCount()) -
                                       static_cast<int64_t>(m_jobRuntime->GetCompletedJobCount()));

    bool completed = syncResult->Wait(m_calculateTimeoutMs);

    if (!completed) {
        WARNLOG("Calculate timeout: job=%s, id=%d plugin_id=%s, timeoutMs=%d",
                jobId.c_str(), req.id(), req.plugin_id().c_str(), m_calculateTimeoutMs);
        WriteResponse(response, ErrorCode::kTimeout, "calculate timeout");
        response->set_job_id(jobId);
        response->set_status("TIMEOUT");
    } else {
        response->set_code(0);
        response->set_message(syncResult->GetMessage());
        response->set_job_id(jobId);
        response->set_status(JobStateToString(syncResult->GetState()));
        if (syncResult->GetState() == JobState::kSuccess) {
            response->set_result(syncResult->GetResult().result());
        }
    }

    if (response->code() != 0) {
        SetHttpStatus(cntl, response->code());
    }

    // proto string 字段按 proto3 JSON 规范会被序列化为 "值"（带引号转义），
    // 此处将 result 字段的内容从 JSON 字符串重新解析为原生 JSON 对象/数组。
    // 例如 result="{\"freq\":100}" → result={"freq":100}
    WriteHttpJsonResponse(cntl, *response, {"result"});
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

void MasterServiceImpl::UpdateWorkerAlgorithms(google::protobuf::RpcController* controller,
                                               const dcp::v1::UpdateWorkerAlgorithmsRequest* request,
                                               dcp::v1::UpdateWorkerAlgorithmsResponse* response,
                                               google::protobuf::Closure* done)
{
    (void)controller;
    brpc::ClosureGuard doneGuard(done);
    UpdateWorkerAlgorithms(*request, response);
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

void MasterServiceImpl::ListModels(google::protobuf::RpcController* controller,
                                    const dcp::v1::ListModelsRequest* /*request*/,
                                    dcp::v1::ListModelsResponse* response, google::protobuf::Closure* done)
{
    brpc::ClosureGuard doneGuard(done);
    brpc::Controller* cntl = static_cast<brpc::Controller*>(controller);

    response->set_code(0);
    response->set_message("ok");

    // 与 ListAlgorithms 一致，通过 executor 获取数据
    auto* executor = m_jobDispatcher->GetExecutor();
    if (executor) {
        auto metas = executor->ListPluginMetas();  // standalone → WorkerComponent; distributed → TODO
        for (const auto& meta : metas) {
            auto* info = response->add_models();
            info->set_plugin_id(meta.pluginId);
            info->set_id(meta.id);
            info->set_model_info(meta.modelInfoJson);
        }
    }

    // 将 models[].model_info 从 JSON 字符串重新解析为原生 JSON 对象。
    // 例如 model_info="{\"inputs\":...}" → model_info={"inputs":...}
    WriteHttpJsonResponse(cntl, *response, {"models.model_info"});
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
