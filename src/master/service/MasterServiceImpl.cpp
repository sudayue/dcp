/**
 * @file service/MasterServiceImpl.cpp
 * @brief Master 统一服务实现
 *
 * 同时支持北向 HTTP API 和南向 RPC API，整合作业管理、作业分发、Worker 注册等核心逻辑。
 *
 * @section master_service_impl_layout 实现分段（与源内 // === 标记对应）
 *
 * - gflags / 构造与析构：输出目录、Channel 选项、析构时等待进行中的 bthread。
 * - Channel 初始化：对 workers.list 使用 file:// 命名服务与连接池、熔断、健康检查。
 * - 作业分发：从 JobRuntime 取 Worker，经 brpc 调用 Worker 上 WorkerService::ExecuteJob。
 * - 核心业务逻辑：Submit/Calculate/Query 等与 JobRuntime、落盘路径协作。
 * - WorkerSchedulerApi：RegisterWorker / UnregisterWorker 委托 JobRuntime 更新注册表与列表文件。
 * - RPC 接口实现：与 HTTP 共用同一套 protobuf 消息时，经 json2pb 或原生 RPC 进入上述逻辑。
 *
 * @section master_service_impl_entry 入口区分
 *
 * 北向 HTTP 经 brpc RESTful 映射到同名 RPC；南向 Worker 相关调用亦走 MasterHttpService。
 * 对 Worker 的下发使用独立 Channel（InitChannel），与 HTTP 监听共存于同一进程。
 */

#include "MasterServiceImpl.h"

#include <filesystem>
#include <fstream>
#include <memory>

#include <gflags/gflags.h>
#include <bthread/bthread.h>
#include <brpc/channel.h>
#include <brpc/closure_guard.h>
#include <brpc/controller.h>
#include <brpc/http_status_code.h>
#include <nlohmann/json.hpp>

#include "model/JobModel.h"
#include "utils/log.h"
#include "executor/LocalJobExecutor.h"

namespace dcp {

/**
 * @brief RESTful 路由映射表（共享定义）
 *
 * StandaloneApp 和 MasterApp 共用此映射，确保两种模式 API 一致。
 * 声明在 MasterServiceImpl.h 中。
 */
const char* kRestfulMapping =
    "/api/v1/jobs/calculate => Calculate, "
    "/api/v1/jobs/submit => SubmitJob, "
    "/api/v1/jobs/status => QueryJob, "
    "/api/v1/algorithms => ListAlgorithms, "
    "/api/v1/maintenance/cleanup => CleanupResults";

namespace {

int ErrorCodeToHttpStatus(int code) {
    switch (static_cast<ErrorCode>(code)) {
        case ErrorCode::kOk:                return brpc::HTTP_STATUS_OK;
        case ErrorCode::kInvalidArgument:   return brpc::HTTP_STATUS_BAD_REQUEST;
        case ErrorCode::kNotFound:          return brpc::HTTP_STATUS_NOT_FOUND;
        case ErrorCode::kConflict:          return brpc::HTTP_STATUS_CONFLICT;
        case ErrorCode::kUnavailable:       return brpc::HTTP_STATUS_SERVICE_UNAVAILABLE;
        case ErrorCode::kTimeout:           return brpc::HTTP_STATUS_GATEWAY_TIMEOUT;
        case ErrorCode::kInternal:
        default:                            return brpc::HTTP_STATUS_INTERNAL_SERVER_ERROR;
    }
}

}  // namespace

// ==================== gflags ====================

DEFINE_string(master_output_dir, "./outputs", "Output directory for job results");
DEFINE_int32(master_retention_hours, 24, "Result retention hours for cleanup");
DEFINE_string(workers_list, "./config/workers.list", "Path to workers list file");
DEFINE_int32(channel_connect_timeout_ms, 3000, "Dispatch channel connect timeout (ms)");
DEFINE_int32(channel_timeout_ms, 120000, "Dispatch channel RPC timeout (ms)");
DEFINE_int32(channel_max_retry, 3, "Dispatch channel max retry count");
DEFINE_int32(calculate_timeout_ms, 120000, "Calculate sync wait timeout (ms)");

// ==================== 构造/析构 ====================

MasterServiceImpl::MasterServiceImpl()
    : MasterServiceImpl(DispatchChannelOptions{
          FLAGS_channel_connect_timeout_ms,
          FLAGS_channel_timeout_ms,
          FLAGS_channel_max_retry
      }) {
    m_outputDir = FLAGS_master_output_dir;
}

MasterServiceImpl::MasterServiceImpl(const DispatchChannelOptions& channelOpts)
    : m_jobRuntime(std::make_unique<JobRuntime>()),
      m_channelOpts(channelOpts),
      m_resultCleanup(FLAGS_master_output_dir, FLAGS_master_retention_hours) {}

void MasterServiceImpl::SetExecutor(std::unique_ptr<JobExecutor> executor) {
    m_executor = std::move(executor);
    if (m_executor) {
        m_runMode = RunMode::kStandalone;
    }
}

void MasterServiceImpl::SetOutputDir(const std::string& outputDir) {
    m_outputDir = outputDir;
}

bool MasterServiceImpl::Init() {
    return Init(FLAGS_workers_list);
}

bool MasterServiceImpl::Init(const std::string& workerListPath) {
    if (!m_jobRuntime->Init(workerListPath)) {
        ERRLOG("Failed to initialize JobRuntime: %s", workerListPath.c_str());
        return false;
    }

    // 本地模式下不需要初始化 RPC Channel
    if (m_runMode == RunMode::kStandalone) {
        INFOLOG("MasterServiceImpl started in STANDALONE mode (local execution, no RPC)");
        return true;
    }

    if (!InitChannel(workerListPath, "rr", m_channelOpts)) {
        ERRLOG("Failed to initialize dispatch channel");
        return false;
    }
    INFOLOG("MasterServiceImpl started in DISTRIBUTED mode (RPC dispatch to Workers)");
    return true;
}

MasterServiceImpl::~MasterServiceImpl() {
    const int64_t maxWaitMs = static_cast<int64_t>(FLAGS_channel_timeout_ms) * 2;
    int64_t waitedMs = 0;
    while (m_runningBthreads.load() > 0 && waitedMs < maxWaitMs) {
        bthread_usleep(1000);
        waitedMs += 1;
    }
    if (m_runningBthreads.load() > 0) {
        WARNLOG("MasterServiceImpl destructor timed out after %ld ms, %ld bthread(s) still running",
                static_cast<long>(maxWaitMs), static_cast<long>(m_runningBthreads.load()));
    }
    INFOLOG("MasterServiceImpl stopped");
}

// ==================== Channel 初始化 ====================

bool MasterServiceImpl::InitChannel(const std::string& workerFile, const std::string& loadBalancer,
                                    const DispatchChannelOptions& opts) {
    m_defaultChannel = std::make_unique<brpc::Channel>();
    brpc::ChannelOptions options;
    options.connection_type = brpc::CONNECTION_TYPE_POOLED;
    options.hc_option.health_check_path = "/health";
    options.enable_circuit_breaker = true;
    options.connect_timeout_ms = opts.connectTimeoutMs;
    options.timeout_ms = opts.timeoutMs;
    options.max_retry = opts.maxRetry;

    std::string namingService = "file://" + workerFile;
    if (m_defaultChannel->Init(namingService.c_str(), loadBalancer.c_str(), &options) != 0) {
        ERRLOG("Failed to init dispatch channel: %s", namingService.c_str());
        return false;
    }
    INFOLOG("Dispatch channel initialized: naming_service=%s, load_balancer=%s",
            namingService.c_str(), loadBalancer.c_str());
    return true;
}

bool MasterServiceImpl::EnsureAlgorithmChannel(const std::string& algorithm) {
    if (m_algorithmChannels.count(algorithm)) return true;

    std::string listPath = m_jobRuntime->GetAlgorithmListPath(algorithm);
    if (!std::filesystem::exists(listPath)) return false;

    auto channel = std::make_unique<brpc::Channel>();
    brpc::ChannelOptions options;
    options.connection_type = brpc::CONNECTION_TYPE_POOLED;
    options.hc_option.health_check_path = "/health";
    options.enable_circuit_breaker = true;
    options.connect_timeout_ms = m_channelOpts.connectTimeoutMs;
    options.timeout_ms = m_channelOpts.timeoutMs;
    options.max_retry = m_channelOpts.maxRetry;

    std::string namingService = "file://" + listPath;
    if (channel->Init(namingService.c_str(), "rr", &options) != 0) {
        ERRLOG("Failed to init algorithm channel: %s", namingService.c_str());
        return false;
    }
    INFOLOG("Algorithm channel initialized: algorithm=%s, naming_service=%s",
            algorithm.c_str(), namingService.c_str());
    m_algorithmChannels[algorithm] = std::move(channel);
    return true;
}

brpc::Channel* MasterServiceImpl::GetChannelForAlgorithm(const std::string& algorithm) {
    auto it = m_algorithmChannels.find(algorithm);
    if (it != m_algorithmChannels.end()) {
        return it->second.get();
    }
    if (EnsureAlgorithmChannel(algorithm)) {
        return m_algorithmChannels[algorithm].get();
    }
    return m_defaultChannel.get();
}

// ==================== 作业分发 ====================

void* MasterServiceImpl::JobRoutine(void* arg) {
    std::unique_ptr<JobDispatchCtx> ctx(static_cast<JobDispatchCtx*>(arg));
    if (!ctx || !ctx->self) {
        return nullptr;
    }

    bool ok = false;
    std::string resultData;
    std::string resultFilename;
    bool hasFilename = false;
    std::string errorMsg;

    // 检查是否使用本地执行器
    if (ctx->self->m_executor) {
        // 本地执行模式
        JobExecutionResult execResult;
        std::string outputDir = ctx->self->m_outputDir.empty() 
            ? FLAGS_master_output_dir : ctx->self->m_outputDir;
        ok = ctx->self->m_executor->Execute(
            ctx->jobId, ctx->algorithm, ctx->payloadJson,
            outputDir, &execResult);

        if (ok && execResult.success) {
            resultData = execResult.resultData;
            resultFilename = execResult.resultFilename;
            hasFilename = execResult.hasFilename;
        } else {
            errorMsg = execResult.message;
        }
    } else {
        // RPC 分布式模式
        brpc::Controller cntl;
        dcp::v1::ExecuteJobRequest req;
        dcp::v1::ExecuteJobResponse resp;
        req.set_job_id(ctx->jobId);
        req.set_payload_json(ctx->payloadJson);
        req.set_algorithm(ctx->algorithm);

        dcp::v1::WorkerService_Stub stub(ctx->channel);
        stub.ExecuteJob(&cntl, &req, &resp, nullptr);

        ok = !cntl.Failed() && resp.success();
        if (ok && !resp.result_data().empty()) {
            resultData = resp.result_data();
            if (resp.has_result_filename()) {
                resultFilename = resp.result_filename();
                hasFilename = true;
            }
        } else if (!ok) {
            errorMsg = cntl.Failed() ? cntl.ErrorText() : resp.message();
        }
    }

    // 处理结果
    std::string outputDir = ctx->self->m_outputDir.empty() 
        ? FLAGS_master_output_dir : ctx->self->m_outputDir;
    if (ok && hasFilename) {
        // 落盘
        std::string dir = outputDir + "/" + ctx->jobId;
        std::filesystem::create_directories(dir);
        std::string resultRef = dir + "/" + resultFilename;

        std::ofstream ofs(resultRef, std::ios::binary);
        ofs.write(resultData.data(),
                  static_cast<std::streamsize>(resultData.size()));

        resultRef = std::filesystem::weakly_canonical(resultRef).string();
        ctx->self->m_jobRuntime->SetJobResult(ctx->jobId, JobState::kRef, resultRef, "ok");
    } else if (ok && !resultData.empty()) {
        // 不落盘
        ctx->self->m_jobRuntime->SetJobResult(ctx->jobId, JobState::kData, resultData, "ok");
    } else if (!ok) {
        ctx->self->m_jobRuntime->SetJobResult(ctx->jobId, JobState::kFailed, "", errorMsg);
    }

    ctx->self->m_runningBthreads.fetch_sub(1);
    return nullptr;
}

bool MasterServiceImpl::ValidateInputPayload(const std::string& payload, std::string* errorMsg) const {
    if (payload.empty()) {
        *errorMsg = "inputPayload is required";
        return false;
    }
    if (payload.front() != '{' || payload.back() != '}') {
        *errorMsg = "inputPayload must be JSON object string";
        return false;
    }
    return true;
}

// ==================== 核心业务逻辑 ====================

void MasterServiceImpl::SubmitJob(const std::string& algorithm,
                                  const std::string& inputPayload,
                                  dcp::v1::SubmitJobResponse* response) {
    if (algorithm.empty()) {
        response->set_code(static_cast<int>(ErrorCode::kInvalidArgument));
        response->set_message("algorithm is required");
        response->set_status("REJECTED");
        return;
    }

    std::string errorMsg;
    if (!ValidateInputPayload(inputPayload, &errorMsg)) {
        response->set_code(static_cast<int>(ErrorCode::kInvalidArgument));
        response->set_message(errorMsg);
        response->set_status("REJECTED");
        return;
    }

    // 创建作业
    m_jobRuntime->CreateJob(algorithm, inputPayload, response);
    if (response->code() != 0) {
        return;
    }

    const std::string& jobId = response->job_id();
    auto* ctx = new JobDispatchCtx;
    ctx->jobId = jobId;
    ctx->payloadJson = m_jobRuntime->GetJobPayload(jobId);
    ctx->algorithm = m_jobRuntime->GetJobAlgorithm(jobId);
    ctx->channel = m_executor ? nullptr : GetChannelForAlgorithm(ctx->algorithm);
    ctx->self = this;

    bthread_t tid;
    m_runningBthreads.fetch_add(1);
    if (bthread_start_background(&tid, nullptr, &MasterServiceImpl::JobRoutine, ctx) != 0) {
        m_runningBthreads.fetch_sub(1);
        delete ctx;
        m_jobRuntime->SetJobResult(jobId, JobState::kFailed, "", "failed to start dispatch bthread");
    }
}

// ==================== WorkerSchedulerApi 实现 ====================

void MasterServiceImpl::RegisterWorker(const dcp::v1::RegisterWorkerRequest& request,
                                       dcp::v1::RegisterWorkerResponse* response) {
    if (request.endpoint().empty()) {
        response->set_code(static_cast<int>(ErrorCode::kInvalidArgument));
        response->set_message("endpoint is required");
        return;
    }
    m_jobRuntime->RegisterWorker(request, response);

    if (response->code() == 0) {
        // Create per-algorithm channels for newly registered algorithms
        for (int i = 0; i < request.supported_algorithms_size(); ++i) {
            EnsureAlgorithmChannel(request.supported_algorithms(i));
        }
    }
}

void MasterServiceImpl::UnregisterWorker(const dcp::v1::UnregisterWorkerRequest& request,
                                         dcp::v1::UnregisterWorkerResponse* response) {
    if (request.endpoint().empty()) {
        response->set_code(static_cast<int>(ErrorCode::kInvalidArgument));
        response->set_message("endpoint is required");
        return;
    }
    m_jobRuntime->UnregisterWorker(request, response);
    INFOLOG("Worker unregistered: endpoint=%s", request.endpoint().c_str());
}

// ==================== RPC 接口实现 ====================

void MasterServiceImpl::SubmitJob(
    google::protobuf::RpcController* controller,
    const dcp::v1::SubmitJobRequest* request,
    dcp::v1::SubmitJobResponse* response,
    google::protobuf::Closure* done) {

    brpc::ClosureGuard doneGuard(done);
    brpc::Controller* cntl = static_cast<brpc::Controller*>(controller);

    if (!m_jobRuntime) {
        response->set_code(500);
        response->set_message("Master service not initialized");
        return;
    }

    std::string algorithm = request->algorithm();
    SubmitJob(algorithm, request->input_payload(), response);

    if (cntl->has_http_request() && response->code() != 0) {
        cntl->http_response().set_status_code(ErrorCodeToHttpStatus(response->code()));
    }
}

void MasterServiceImpl::QueryJob(
    google::protobuf::RpcController* controller,
    const dcp::v1::QueryJobRequest* request,
    dcp::v1::QueryJobResponse* response,
    google::protobuf::Closure* done) {

    brpc::ClosureGuard doneGuard(done);
    brpc::Controller* cntl = static_cast<brpc::Controller*>(controller);

    if (!m_jobRuntime) {
        response->set_code(500);
        response->set_message("Master service not initialized");
        return;
    }

    std::string jobId = request->job_id();
    if (jobId.empty() && cntl->has_http_request()) {
        const std::string* q = cntl->http_request().uri().GetQuery("job_id");
        if (q != nullptr && !q->empty()) {
            jobId = *q;
        }
    }

    if (jobId.empty()) {
        response->set_code(static_cast<int>(ErrorCode::kInvalidArgument));
        response->set_message("job_id is required");
    } else {
        m_jobRuntime->QueryJob(jobId, response);
    }

    if (cntl->has_http_request() && response->code() != 0) {
        cntl->http_response().set_status_code(ErrorCodeToHttpStatus(response->code()));
    }
}

void MasterServiceImpl::Calculate(
    google::protobuf::RpcController* controller,
    const dcp::v1::CalculateRequest* request,
    dcp::v1::CalculateResponse* response,
    google::protobuf::Closure* done) {

    brpc::ClosureGuard doneGuard(done);
    brpc::Controller* cntl = static_cast<brpc::Controller*>(controller);

    if (!m_jobRuntime) {
        response->set_code(500);
        response->set_message("Master service not initialized");
        return;
    }

    std::string algorithm = request->algorithm();
    if (algorithm.empty()) {
        response->set_code(static_cast<int>(ErrorCode::kInvalidArgument));
        response->set_message("algorithm is required");
        return;
    }

    std::string errorMsg;
    if (!ValidateInputPayload(request->input_payload(), &errorMsg)) {
        response->set_code(static_cast<int>(ErrorCode::kInvalidArgument));
        response->set_message(errorMsg);
        return;
    }

    // 创建作业
    dcp::v1::SubmitJobResponse submitResp;
    m_jobRuntime->CreateJob(algorithm, request->input_payload(), &submitResp);
    if (submitResp.code() != 0) {
        response->set_code(submitResp.code());
        response->set_message(submitResp.message());
        if (cntl->has_http_request()) {
            cntl->http_response().set_status_code(ErrorCodeToHttpStatus(submitResp.code()));
        }
        return;
    }

    std::string jobId = submitResp.job_id();
    auto* ctx = new JobDispatchCtx;
    ctx->jobId = jobId;
    ctx->payloadJson = m_jobRuntime->GetJobPayload(jobId);
    ctx->algorithm = m_jobRuntime->GetJobAlgorithm(jobId);
    ctx->channel = m_executor ? nullptr : GetChannelForAlgorithm(ctx->algorithm);
    ctx->self = this;

    bthread_t tid;
    m_runningBthreads.fetch_add(1);
    if (bthread_start_background(&tid, nullptr, &MasterServiceImpl::JobRoutine, ctx) != 0) {
        m_runningBthreads.fetch_sub(1);
        delete ctx;
        m_jobRuntime->SetJobResult(jobId, JobState::kFailed, "", "failed to start dispatch bthread");
    }

    // 等待完成
    int64_t deadlineMs = FLAGS_calculate_timeout_ms;
    int64_t elapsedMs = 0;
    const int64_t pollIntervalMs = 50;
    dcp::v1::QueryJobResponse queryResp;

    while (elapsedMs < deadlineMs) {
        m_jobRuntime->QueryJob(jobId, &queryResp);
        std::string st = queryResp.status();
        if (st == "SUCCESS" || st == "FAILED") {
            break;
        }
        bthread_usleep(pollIntervalMs * 1000);
        elapsedMs += pollIntervalMs;
    }

    if (elapsedMs >= deadlineMs) {
        response->set_code(static_cast<int>(ErrorCode::kTimeout));
        response->set_message("calculate timeout");
        response->set_job_id(jobId);
        response->set_status("TIMEOUT");
    } else {
        response->set_code(queryResp.code());
        response->set_message(queryResp.message());
        response->set_job_id(jobId);
        response->set_status(queryResp.status());
        response->set_result_ref(queryResp.result_ref());
    }

    if (cntl->has_http_request() && response->code() != 0) {
        cntl->http_response().set_status_code(ErrorCodeToHttpStatus(response->code()));
    }
}

void MasterServiceImpl::CleanupResults(
    google::protobuf::RpcController* controller,
    const dcp::v1::CleanupRequest* request,
    dcp::v1::CleanupResponse* response,
    google::protobuf::Closure* done) {

    // ClosureGuard 确保 done 被正确调用
    brpc::ClosureGuard doneGuard(done);

    // Set retention hours from request, default to 24 if not specified
    int retentionHours = request->retention_hours();
    if (retentionHours <= 0)
        retentionHours = 24;
    m_resultCleanup.SetRetentionHours(retentionHours);

    // Perform result cleanup
    const int deletedCount = m_resultCleanup.Cleanup();
    const uint64_t totalSize = m_resultCleanup.GetTotalSize();

    response->set_success(true);
    response->set_deleted_count(deletedCount);
    response->set_total_size_bytes(totalSize);
    response->set_retention_hours(retentionHours);

    // Controller 用于获取 HTTP 请求信息
    brpc::Controller* cntl = static_cast<brpc::Controller*>(controller);
    if (cntl->has_http_request()) {
        const std::string* header = cntl->http_request().GetHeader("X-Request-Id");
        if (header != nullptr && !header->empty()) {
            response->set_request_id(*header);
        }
    }
}

void MasterServiceImpl::RegisterWorker(
    google::protobuf::RpcController* controller,
    const dcp::v1::RegisterWorkerRequest* request,
    dcp::v1::RegisterWorkerResponse* response,
    google::protobuf::Closure* done) {

    (void)controller;
    // ClosureGuard 确保 done 被正确调用
    brpc::ClosureGuard doneGuard(done);

    if (!m_jobRuntime) {
        response->set_code(500);
        response->set_message("Master service not initialized");
        return;
    }
    RegisterWorker(*request, response);
}

void MasterServiceImpl::UnregisterWorker(
    google::protobuf::RpcController* controller,
    const dcp::v1::UnregisterWorkerRequest* request,
    dcp::v1::UnregisterWorkerResponse* response,
    google::protobuf::Closure* done) {

    (void)controller;
    brpc::ClosureGuard doneGuard(done);

    if (!m_jobRuntime) {
        response->set_code(500);
        response->set_message("Master service not initialized");
        return;
    }
    UnregisterWorker(*request, response);
}

void MasterServiceImpl::ListAlgorithms(
    google::protobuf::RpcController* controller,
    const dcp::v1::ListAlgorithmsRequest* /*request*/,
    dcp::v1::ListAlgorithmsResponse* response,
    google::protobuf::Closure* done) {

    (void)controller;
    brpc::ClosureGuard doneGuard(done);

    if (!m_jobRuntime) {
        response->set_code(500);
        response->set_message("Master service not initialized");
        return;
    }

    response->set_code(0);
    response->set_message("ok");

    // 本地模式使用 executor 返回算法列表
    if (m_executor) {
        auto algorithms = m_executor->ListAlgorithms();
        for (const auto& name : algorithms) {
            auto* info = response->add_algorithms();
            info->set_name(name);
            info->set_worker_count(1);
        }
    } else {
        // 分布式模式使用 JobRuntime 返回
        auto algorithms = m_jobRuntime->ListAlgorithms();
        for (const auto& pair : algorithms) {
            auto* info = response->add_algorithms();
            info->set_name(pair.first);
            info->set_worker_count(pair.second);
        }
    }
}

}  // namespace dcp
