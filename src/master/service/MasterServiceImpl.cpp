/**
 * @file service/MasterServiceImpl.cpp
 * @brief Master 统一服务实现
 *
 * 同时支持北向 HTTP API 和南向 RPC API，整合作业管理、作业分发、Worker 注册等核心逻辑。
 *
 * @section master_service_impl_layout 实现分段（与源内 // === 标记对应）
 *
 * - gflags / 构造与析构：输出目录、Channel 选项、析构时等待进行中的 bthread。
 * - 作业分发：从 JobRuntime 取 Worker，经 brpc 调用 Worker 上 WorkerService::ExecuteJob。
 * - 核心业务逻辑：Submit/Calculate/Query 等与 JobRuntime、落盘路径协作。
 * - WorkerSchedulerApi：RegisterWorker / UnregisterWorker 委托 JobRuntime 更新注册表与列表文件。
 * - RPC 接口实现：与 HTTP 共用同一套 protobuf 消息时，经 json2pb 或原生 RPC 进入上述逻辑。
 *
 * @section master_service_impl_unified 统一执行路径
 *
 * 两种运行模式（单机/分布式）均通过 JobExecutor 抽象统一执行路径：
 * - 单机模式：StandaloneApp 注入 LocalJobExecutor
 * - 分布式模式：Init 时自动创建 RpcJobExecutor
 * JobRoutine 中不再有 if/else 分支，统一调用 m_executor->Execute()。
 */

#include "MasterServiceImpl.h"

#include <filesystem>
#include <fstream>
#include <memory>

#include <gflags/gflags.h>
#include <bthread/bthread.h>
#include <butil/time.h>
#include <brpc/closure_guard.h>
#include <brpc/controller.h>
#include <brpc/http_status_code.h>
#include <nlohmann/json.hpp>

#include "model/JobModel.h"
#include "utils/log.h"
#include "executor/LocalJobExecutor.h"
#include "executor/RpcJobExecutor.h"
#include "metrics/Metrics.h"
#include "plugin_runtime.pb.h"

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

/**
 * @brief 校验文件名是否为安全的单级组件（不含路径分隔符和穿越序列）
 *
 * 拒绝含 '/', '\', '\0' 或 ".." 的字符串，防止路径穿越。
 */
bool IsSafeFilenameComponent(const std::string& name) {
    if (name.empty() || name.find('/') != std::string::npos ||
        name.find('\\') != std::string::npos || name.find('\0') != std::string::npos ||
        name == "." || name == ".." || name.find("../") != std::string::npos) {
        return false;
    }
    return true;
}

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
DEFINE_int32(max_completed_jobs, 1000, "Maximum completed jobs to keep in memory (0=unlimited)");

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
      m_channelManager(std::make_unique<DispatchChannelManager>(channelOpts, m_jobRuntime.get())),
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

    // 设置已完成作业淘汰上限
    m_jobRuntime->SetMaxCompletedJobs(static_cast<size_t>(FLAGS_max_completed_jobs));

    // 单机模式（已通过 SetExecutor 注入 LocalJobExecutor）：不需要初始化 RPC Channel
    if (m_runMode == RunMode::kStandalone) {
        INFOLOG("MasterServiceImpl started in STANDALONE mode (local execution, no RPC)");
        return true;
    }

    // 分布式模式：初始化 Channel 并创建 RpcJobExecutor
    if (!m_channelManager->InitDefaultChannel(workerListPath, "rr")) {
        ERRLOG("Failed to initialize dispatch channel");
        return false;
    }

    // 创建 RpcJobExecutor，通过 ChannelProvider 回调获取 Channel
    auto rpcExecutor = std::make_unique<RpcJobExecutor>(
        [this](const std::string& algo) -> brpc::Channel* {
            return m_channelManager->GetChannelForAlgorithm(algo);
        });
    SetExecutor(std::move(rpcExecutor));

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

// ==================== 作业分发 ====================

void MasterServiceImpl::DispatchJobAsync(const std::string& jobId) {
    auto ctx = std::make_unique<JobDispatchCtx>();
    ctx->jobId = jobId;
    const auto* payloadJson = m_jobRuntime->GetJobPayloadJson(jobId);
    if (payloadJson) {
        ctx->payloadJson = *payloadJson;
    }
    ctx->algorithm = m_jobRuntime->GetJobAlgorithm(jobId);
    ctx->outputDir = m_outputDir.empty() ? FLAGS_master_output_dir : m_outputDir;
    ctx->self = this;

    bthread_t tid;
    m_runningBthreads.fetch_add(1);
    if (bthread_start_background(&tid, nullptr, &MasterServiceImpl::JobRoutine,
                                  static_cast<void*>(ctx.get())) != 0) {
        m_runningBthreads.fetch_sub(1);
        // ctx 由 unique_ptr 析构自动释放
        dcp::plugin::v1::AlgorithmResult emptyResult;
        m_jobRuntime->SetJobResult(jobId, JobState::kFailed, emptyResult,
                                   "failed to start dispatch bthread");
        return;
    }
    // 所有权转移给 bthread；JobRoutine 内部用 unique_ptr 接管
    ctx.release();
}

void* MasterServiceImpl::JobRoutine(void* arg) {
    std::unique_ptr<JobDispatchCtx> ctx(static_cast<JobDispatchCtx*>(arg));
    if (!ctx || !ctx->self) {
        return nullptr;
    }

    int64_t startTimeMs = butil::gettimeofday_ms();

    // 构造 PluginExecuteRequest（所有上下文参数内化到 Message）
    dcp::plugin::v1::PluginExecuteRequest execRequest;
    execRequest.set_request_id(ctx->jobId);
    execRequest.set_algorithm(ctx->algorithm);
    execRequest.set_output_dir(ctx->outputDir);

    execRequest.set_payload_json(ctx->payloadJson);

    // 统一执行路径：通过 JobExecutor 抽象调用（单机/分布式无分支）
    dcp::plugin::v1::PluginExecuteResponse execResponse;

    if (!ctx->self->m_executor) {
        ERRLOG("JobRoutine: executor not initialized for job=%s", ctx->jobId.c_str());
        dcp::plugin::v1::AlgorithmResult emptyResult;
        ctx->self->m_jobRuntime->SetJobResult(ctx->jobId, JobState::kFailed, emptyResult,
                                               "executor not initialized");
        ctx->self->m_runningBthreads.fetch_sub(1);
        return nullptr;
    }

    bool ok = ctx->self->m_executor->Execute(&execRequest, &execResponse);

    bool isBusinessSuccess = ok && execResponse.code() == 0;
    std::string errorMsg = execResponse.message();

    // 处理结果
    if (ok && isBusinessSuccess) {
        const auto& algoResult = execResponse.result();

        switch (algoResult.result_type()) {
            case dcp::plugin::v1::AlgorithmResult::RESULT_TYPE_FILE_REF: {
                // 落盘
                const std::string& resultFilename = algoResult.result_filename();
                const std::string& resultData = algoResult.result_data();

                // 校验文件名安全性，拒绝路径穿越
                if (!IsSafeFilenameComponent(resultFilename)) {
                    ERRLOG("Rejected unsafe result filename: %s", resultFilename.c_str());
                    ctx->self->m_jobRuntime->SetJobResult(ctx->jobId, JobState::kFailed,
                                                           dcp::plugin::v1::AlgorithmResult(),
                                                           "unsafe result filename rejected");
                    break;
                }

                std::string dir = ctx->outputDir + "/" + ctx->jobId;
                std::filesystem::create_directories(dir);
                std::string resultRef = dir + "/" + resultFilename;

                std::ofstream ofs(resultRef, std::ios::binary);
                if (!ofs.is_open()) {
                    ERRLOG("Failed to open result file: %s", resultRef.c_str());
                    ctx->self->m_jobRuntime->SetJobResult(ctx->jobId, JobState::kFailed,
                                                           dcp::plugin::v1::AlgorithmResult(),
                                                           "failed to open result file");
                    break;
                }
                ofs.write(resultData.data(),
                          static_cast<std::streamsize>(resultData.size()));
                if (!ofs.good()) {
                    ERRLOG("Failed to write result file: %s", resultRef.c_str());
                    ctx->self->m_jobRuntime->SetJobResult(ctx->jobId, JobState::kFailed,
                                                           dcp::plugin::v1::AlgorithmResult(),
                                                           "failed to write result file");
                    break;
                }

                resultRef = std::filesystem::weakly_canonical(resultRef).string();
                // 构造只含路径的 AlgorithmResult 用于存储
                dcp::plugin::v1::AlgorithmResult storageResult;
                storageResult.set_result_type(dcp::plugin::v1::AlgorithmResult::RESULT_TYPE_FILE_REF);
                storageResult.set_result_filename(resultFilename);
                // 存储时不含 result_data（文件已落盘）
                ctx->self->m_jobRuntime->SetJobResult(ctx->jobId, JobState::kRef, storageResult, "ok");
                break;
            }
            case dcp::plugin::v1::AlgorithmResult::RESULT_TYPE_JSON:
            case dcp::plugin::v1::AlgorithmResult::RESULT_TYPE_TEXT: {
                // 不落盘
                ctx->self->m_jobRuntime->SetJobResult(ctx->jobId, JobState::kData, algoResult, "ok");
                break;
            }
            default: {
                // 无结果数据
                dcp::plugin::v1::AlgorithmResult emptyResult;
                ctx->self->m_jobRuntime->SetJobResult(ctx->jobId, JobState::kData, emptyResult, "ok");
                break;
            }
        }
    } else if (!ok) {
        dcp::plugin::v1::AlgorithmResult emptyResult;
        ctx->self->m_jobRuntime->SetJobResult(ctx->jobId, JobState::kFailed, emptyResult, errorMsg);
    } else {
        // ok=true 但 code!=0：业务层失败
        dcp::plugin::v1::AlgorithmResult emptyResult;
        ctx->self->m_jobRuntime->SetJobResult(ctx->jobId, JobState::kFailed, emptyResult, errorMsg);
    }

    // 记录指标
    int64_t elapsedMs = butil::gettimeofday_ms() - startTimeMs;
    metrics::jobLatency << elapsedMs;
    if (isBusinessSuccess) {
        metrics::jobSucceeded << 1;
    } else {
        metrics::jobFailed << 1;
        if (!ok) {
            metrics::dispatchRpcFailed << 1;
        }
    }
    metrics::jobRunningCount.set_value(
        static_cast<int64_t>(ctx->self->m_jobRuntime->GetJobCount()) -
        static_cast<int64_t>(ctx->self->m_jobRuntime->GetCompletedJobCount()));

    ctx->self->m_runningBthreads.fetch_sub(1);
    return nullptr;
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

    if (inputPayload.empty()) {
        response->set_code(static_cast<int>(ErrorCode::kInvalidArgument));
        response->set_message("inputPayload is required");
        response->set_status("REJECTED");
        return;
    }

    // 分布式模式下：检查是否有 Worker 支持该算法
    if (m_runMode == RunMode::kDistributed && !m_jobRuntime->HasAlgorithm(algorithm)) {
        response->set_code(static_cast<int>(ErrorCode::kNotFound));
        response->set_message("no worker supports algorithm: " + algorithm);
        response->set_status("REJECTED");
        return;
    }

    // 创建作业
    m_jobRuntime->CreateJob(algorithm, inputPayload, response);
    if (response->code() != 0) {
        return;
    }

    // 异步分发
    DispatchJobAsync(response->job_id());

    // 记录指标
    metrics::jobSubmitted << 1;
    metrics::jobRunningCount.set_value(
        static_cast<int64_t>(m_jobRuntime->GetJobCount()) -
        static_cast<int64_t>(m_jobRuntime->GetCompletedJobCount()));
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
            m_channelManager->EnsureAlgorithmChannel(request.supported_algorithms(i));
        }
        metrics::workerCount.set_value(static_cast<int64_t>(m_jobRuntime->GetWorkerCount()));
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
    if (response->code() == 0) {
        metrics::workerCount.set_value(static_cast<int64_t>(m_jobRuntime->GetWorkerCount()));
    }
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

    // 参数校验
    if (algorithm.empty()) {
        response->set_code(static_cast<int>(ErrorCode::kInvalidArgument));
        response->set_message("algorithm is required");
        if (cntl->has_http_request()) {
            cntl->http_response().set_status_code(ErrorCodeToHttpStatus(response->code()));
        }
        return;
    }

    // 分布式模式下：检查是否有 Worker 支持该算法
    if (m_runMode == RunMode::kDistributed && !m_jobRuntime->HasAlgorithm(algorithm)) {
        response->set_code(static_cast<int>(ErrorCode::kNotFound));
        response->set_message("no worker supports algorithm: " + algorithm);
        if (cntl->has_http_request()) {
            cntl->http_response().set_status_code(ErrorCodeToHttpStatus(response->code()));
        }
        return;
    }

    // 空 input_payload 直接拒绝
    if (request->input_payload().empty()) {
        response->set_code(static_cast<int>(ErrorCode::kInvalidArgument));
        response->set_message("input_payload is required");
        if (cntl->has_http_request()) {
            cntl->http_response().set_status_code(ErrorCodeToHttpStatus(response->code()));
        }
        return;
    }

    m_jobRuntime->CreateJob(algorithm, request->input_payload(), response);
    if (response->code() != 0) {
        if (cntl->has_http_request()) {
            cntl->http_response().set_status_code(ErrorCodeToHttpStatus(response->code()));
        }
        return;
    }

    // 异步分发作业
    DispatchJobAsync(response->job_id());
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

    // 分布式模式下：检查是否有 Worker 支持该算法
    if (m_runMode == RunMode::kDistributed && !m_jobRuntime->HasAlgorithm(algorithm)) {
        response->set_code(static_cast<int>(ErrorCode::kNotFound));
        response->set_message("no worker supports algorithm: " + algorithm);
        if (cntl->has_http_request()) {
            cntl->http_response().set_status_code(ErrorCodeToHttpStatus(response->code()));
        }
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

    // 异步分发
    DispatchJobAsync(jobId);

    // 等待完成（条件变量替代轮询）
    bool completed = m_jobRuntime->WaitForJobCompletion(jobId, FLAGS_calculate_timeout_ms);

    if (!completed) {
        response->set_code(static_cast<int>(ErrorCode::kTimeout));
        response->set_message("calculate timeout");
        response->set_job_id(jobId);
        response->set_status("TIMEOUT");
    } else {
        dcp::v1::QueryJobResponse queryResp;
        m_jobRuntime->QueryJob(jobId, &queryResp);
        if (queryResp.code() != 0) {
            // 作业已完成但被淘汰（WaitForJobCompletion 确认完成，但 QueryJob 时已不存在）
            // 返回成功但注明作业已被清理
            response->set_code(0);
            response->set_message("job completed but evicted from memory");
            response->set_job_id(jobId);
            response->set_status("COMPLETED_EVICTED");
        } else {
            response->set_code(queryResp.code());
            response->set_message(queryResp.message());
            response->set_job_id(jobId);
            response->set_status(queryResp.status());
            response->mutable_result()->CopyFrom(queryResp.result());
        }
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

    // 同时淘汰内存中超出上限的已完成作业
    m_jobRuntime->EvictCompletedJobs();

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

    // 优先从 executor 获取算法列表（单机模式）
    auto executorAlgorithms = m_executor ? m_executor->ListAlgorithms() : std::vector<std::string>{};
    if (!executorAlgorithms.empty()) {
        for (const auto& name : executorAlgorithms) {
            auto* info = response->add_algorithms();
            info->set_name(name);
            info->set_worker_count(1);
        }
    } else {
        // 分布式模式从 JobRuntime 获取
        auto algorithms = m_jobRuntime->ListAlgorithms();
        for (const auto& pair : algorithms) {
            auto* info = response->add_algorithms();
            info->set_name(pair.first);
            info->set_worker_count(pair.second);
        }
    }
}

}  // namespace dcp
