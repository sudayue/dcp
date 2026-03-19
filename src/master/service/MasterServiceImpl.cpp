/**
 * @file service/MasterServiceImpl.cpp
 * @brief Master 统一服务实现
 *
 * 同时支持北向 HTTP API 和南向 RPC API，整合作业管理、任务分发、Worker 注册等核心逻辑。
 */

#include "MasterServiceImpl.h"

#include <filesystem>
#include <fstream>
#include <memory>

#include <gflags/gflags.h>
#include <uuid/uuid.h>
#include <bthread/bthread.h>
#include <brpc/channel.h>
#include <brpc/closure_guard.h>
#include <brpc/controller.h>
#include <brpc/http_status_code.h>
#include <nlohmann/json.hpp>

#include "model/JobModel.h"
#include "registry/AlgorithmRegistry.h"
#include "shard/GenericShardProcessor.h"
#include "policy/MergePolicy.h"
#include "utils/log.h"

namespace dcp {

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

std::string GenerateUuid() {
    uuid_t uuid;
    uuid_generate_random(uuid);
    char buf[37];
    uuid_unparse_lower(uuid, buf);
    return std::string(buf);
}

std::string BuildShardKey(const nlohmann::json& payload) {
    // Generic shard key: concatenate all scalar (non-object, non-array) top-level values
    // to form a unique identifier for this shard configuration.
    std::string key;
    for (auto& [k, v] : payload.items()) {
        if (k == "algorithm" || k == "outputDir" || k == "taskId") continue;
        if (v.is_number()) {
            if (!key.empty()) key += "_";
            double d = v.get<double>();
            if (d == static_cast<double>(static_cast<int64_t>(d)))
                key += k + std::to_string(static_cast<int64_t>(d));
            else
                key += k + std::to_string(d);
        } else if (v.is_string()) {
            if (!key.empty()) key += "_";
            key += k + v.get<std::string>();
        }
    }
    return key;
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
      }) {}

MasterServiceImpl::MasterServiceImpl(const DispatchChannelOptions& channelOpts)
    : m_jobRuntime(std::make_unique<JobRuntime>()),
      m_channelOpts(channelOpts),
      m_resultCleanup(FLAGS_master_output_dir, FLAGS_master_retention_hours) {}

bool MasterServiceImpl::Init() {
    return Init(FLAGS_workers_list);
}

bool MasterServiceImpl::Init(const std::string& workerListPath) {
    if (!m_jobRuntime->Init(workerListPath)) {
        ERRLOG("Failed to initialize JobRuntime: %s", workerListPath.c_str());
        return false;
    }
    if (!InitChannel(workerListPath, "rr", m_channelOpts)) {
        ERRLOG("Failed to initialize dispatch channel");
        return false;
    }
    INFOLOG("MasterServiceImpl started");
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

// ==================== 任务分发 ====================

void* MasterServiceImpl::TaskRoutine(void* arg) {
    std::unique_ptr<TaskDispatchCtx> ctx(static_cast<TaskDispatchCtx*>(arg));
    if (!ctx || !ctx->self) {
        return nullptr;
    }

    brpc::Controller cntl;
    dcp::v1::ExecuteTaskRequest req;
    dcp::v1::ExecuteTaskResponse resp;
    req.set_task_id(ctx->taskId);
    req.set_job_id(ctx->jobId);
    req.set_payload_json(ctx->payloadJson);
    req.set_algorithm(ctx->algorithm);

    dcp::v1::WorkerService_Stub stub(ctx->channel);
    stub.ExecuteTask(&cntl, &req, &resp, nullptr);

    bool ok = !cntl.Failed() && resp.success();
    std::string resultRef;

    if (ok && !resp.result_data().empty()) {
        std::string dir = FLAGS_master_output_dir + "/" + ctx->jobId;
        std::filesystem::create_directories(dir);

        auto* reg = ctx->self->m_algorithmRegistry;
        std::string ext = reg ? reg->Get(ctx->algorithm).resultExtension : ".json";
        if (ctx->shardKey.empty()) {
            resultRef = dir + "/result" + ext;
        } else {
            resultRef = dir + "/" + ctx->shardKey + ext;
        }

        std::ofstream ofs(resultRef, std::ios::binary);
        ofs.write(resp.result_data().data(),
                  static_cast<std::streamsize>(resp.result_data().size()));
        
        // 转换为绝对路径（规范化，去掉 ./ 和 ../）
        resultRef = std::filesystem::weakly_canonical(resultRef).string();
    }

    ctx->self->m_jobRuntime->CompleteTask(
        ctx->taskId, ok, resultRef,
        ok ? resp.message() : cntl.ErrorText());

    ctx->self->m_runningBthreads.fetch_sub(1);
    return nullptr;
}

void MasterServiceImpl::SingleShardFastPath(const std::string& algorithm,
                                            const std::string& payload,
                                            SingleShardResult& result) {
    brpc::Controller cntl;
    dcp::v1::ExecuteTaskRequest req;
    dcp::v1::ExecuteTaskResponse resp;
    req.set_task_id("sync-" + GenerateUuid());
    req.set_job_id("");
    req.set_payload_json(payload);
    req.set_algorithm(algorithm);

    auto* channel = GetChannelForAlgorithm(algorithm);
    dcp::v1::WorkerService_Stub stub(channel);
    stub.ExecuteTask(&cntl, &req, &resp, nullptr);

    if (!cntl.Failed() && resp.success() && !resp.result_data().empty()) {
        std::string ext = m_algorithmRegistry
            ? m_algorithmRegistry->Get(algorithm).resultExtension
            : ".json";
        std::string syncDir = FLAGS_master_output_dir + "/sync";
        std::filesystem::create_directories(syncDir);
        std::string syncId = GenerateUuid();
        std::string path = syncDir + "/" + syncId + ext;

        std::ofstream ofs(path, std::ios::binary);
        if (ofs.is_open()) {
            ofs.write(resp.result_data().data(),
                      static_cast<std::streamsize>(resp.result_data().size()));
            result.code      = 0;
            result.message   = "ok";
            result.status    = "SUCCESS";
            // 转换为绝对路径（规范化，去掉 ./ 和 ../）
            result.resultRef = std::filesystem::weakly_canonical(path).string();
            result.jobId     = "sync-" + syncId;
            return;
        }
    }
    if (!cntl.Failed() && resp.success()) {
        result.code    = static_cast<int>(ErrorCode::kInternal);
        result.message = "empty result from worker";
        result.status  = "REJECTED";
        return;
    }
    result.code    = static_cast<int>(ErrorCode::kInternal);
    result.message = cntl.Failed() ? cntl.ErrorText() : resp.message();
    result.status  = "REJECTED";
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

bool MasterServiceImpl::ParseAndShard(const std::string& inputPayload,
                                      std::vector<std::string>& shardPayloads,
                                      std::vector<std::string>& shardKeys,
                                      std::string& errorMsg) {
    try {
        auto baseConfig = nlohmann::json::parse(inputPayload);
        auto shardConfigs = GenericShardProcessor::GenerateShards(baseConfig);
        for (auto& shard : shardConfigs) {
            shardPayloads.push_back(shard.dump());
            shardKeys.push_back(BuildShardKey(shard));
        }
    } catch (const std::exception& e) {
        errorMsg = e.what();
        return false;
    }
    if (shardPayloads.empty()) {
        shardPayloads.push_back(inputPayload);
        shardKeys.push_back("");
    }
    return true;
}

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

    std::vector<std::string> shardPayloads;
    std::vector<std::string> shardKeys;
    bool shardingFailed = !ParseAndShard(inputPayload, shardPayloads, shardKeys, errorMsg);
    if (shardingFailed) {
        ERRLOG("Failed to parse/shard input payload: %s", errorMsg.c_str());
    }

    // Single-shard fast path: sync call Worker, no Job creation
    if (shardPayloads.size() == 1) {
        SingleShardResult result;
        SingleShardFastPath(algorithm, shardPayloads[0], result);
        response->set_code(result.code);
        response->set_message(result.message);
        response->set_status(result.status);
        if (!result.resultRef.empty()) response->set_result_ref(result.resultRef);
        if (!result.jobId.empty())     response->set_job_id(result.jobId);
        return;
    }

    m_jobRuntime->CreateJob(algorithm, shardPayloads, shardKeys, response);
    if (shardingFailed && response->code() == 0) {
        response->set_message(
            "Sharding failed (parse/shard exception), job submitted as single task.");
    }
    if (response->code() != 0) {
        return;
    }

    dcp::v1::QueryJobResponse queryResp;
    m_jobRuntime->QueryJob(response->job_id(), &queryResp);
    for (const auto& task : queryResp.tasks()) {
        m_jobRuntime->SetTaskRunning(task.task_id());

        auto* ctx = new TaskDispatchCtx;
        ctx->taskId = task.task_id();
        ctx->jobId = queryResp.job_id();
        ctx->payloadJson = m_jobRuntime->GetTaskPayload(task.task_id());
        ctx->algorithm = m_jobRuntime->GetTaskAlgorithm(task.task_id());
        ctx->shardKey = m_jobRuntime->GetTaskShardKey(task.task_id());
        ctx->channel = GetChannelForAlgorithm(ctx->algorithm);
        ctx->self = this;

        bthread_t tid;
        m_runningBthreads.fetch_add(1);
        if (bthread_start_background(&tid, nullptr, &MasterServiceImpl::TaskRoutine, ctx) != 0) {
            m_runningBthreads.fetch_sub(1);
            delete ctx;
            m_jobRuntime->CompleteTask(task.task_id(), false, "", "failed to start dispatch bthread");
        }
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
        // 填充 AlgorithmRegistry：从 algorithm_meta 字段提取聚合策略和结果扩展名
        if (m_algorithmRegistry) {
            for (const auto& meta : request.algorithm_meta()) {
                AlgorithmMeta regMeta;
                regMeta.name = meta.name();
                regMeta.mergePolicy = MergePolicyFromString(meta.merge_policy());
                regMeta.resultExtension = meta.result_extension().empty()
                    ? ".json" : meta.result_extension();
                m_algorithmRegistry->Register(regMeta);
                INFOLOG("Registered algorithm meta: %s (policy=%s, ext=%s)",
                        regMeta.name.c_str(),
                        MergePolicyToString(regMeta.mergePolicy).c_str(),
                        regMeta.resultExtension.c_str());
            }
        }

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

    std::vector<std::string> shardPayloads;
    std::vector<std::string> shardKeys;
    std::string shardError;
    if (!ParseAndShard(request->input_payload(), shardPayloads, shardKeys, shardError)) {
        ERRLOG("Calculate: failed to parse/shard: %s", shardError.c_str());
        response->set_code(static_cast<int>(ErrorCode::kInvalidArgument));
        response->set_message("invalid input_payload");
        return;
    }

    // Single-shard fast path
    if (shardPayloads.size() == 1) {
        SingleShardResult result;
        SingleShardFastPath(algorithm, shardPayloads[0], result);
        response->set_code(result.code);
        response->set_message(result.message);
        response->set_status(result.status);
        response->set_result_ref(result.resultRef);
        response->set_job_id(result.jobId);
        if (cntl->has_http_request() && result.code != 0) {
            cntl->http_response().set_status_code(ErrorCodeToHttpStatus(result.code));
        }
        return;
    }

    // Multi-shard: CreateJob + dispatch + poll until done
    dcp::v1::SubmitJobResponse submitResp;
    m_jobRuntime->CreateJob(algorithm, shardPayloads, shardKeys, &submitResp);
    if (submitResp.code() != 0) {
        response->set_code(submitResp.code());
        response->set_message(submitResp.message());
        if (cntl->has_http_request()) {
            cntl->http_response().set_status_code(ErrorCodeToHttpStatus(submitResp.code()));
        }
        return;
    }

    std::string jobId = submitResp.job_id();
    dcp::v1::QueryJobResponse queryResp;
    m_jobRuntime->QueryJob(jobId, &queryResp);
    for (const auto& taskInfo : queryResp.tasks()) {
        const std::string& taskId = taskInfo.task_id();
        m_jobRuntime->SetTaskRunning(taskId);
        auto* ctx = new TaskDispatchCtx;
        ctx->taskId = taskId;
        ctx->jobId = jobId;
        ctx->payloadJson = m_jobRuntime->GetTaskPayload(taskId);
        ctx->algorithm = m_jobRuntime->GetTaskAlgorithm(taskId);
        ctx->shardKey = m_jobRuntime->GetTaskShardKey(taskId);
        ctx->channel = GetChannelForAlgorithm(algorithm);
        ctx->self = this;

        bthread_t tid;
        m_runningBthreads.fetch_add(1);
        if (bthread_start_background(&tid, nullptr, &MasterServiceImpl::TaskRoutine, ctx) != 0) {
            m_runningBthreads.fetch_sub(1);
            delete ctx;
            m_jobRuntime->CompleteTask(taskId, false, "", "failed to start dispatch bthread");
        }
    }

    int64_t deadlineMs = FLAGS_calculate_timeout_ms;
    int64_t elapsedMs = 0;
    const int64_t pollIntervalMs = 50;

    while (elapsedMs < deadlineMs) {
        m_jobRuntime->QueryJob(jobId, &queryResp);
        std::string st = queryResp.status();
        if (st == "SUCCESS" || st == "FAILED" || st == "CANCELED") {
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

void MasterServiceImpl::CancelJob(
    google::protobuf::RpcController* controller,
    const dcp::v1::CancelJobRequest* request,
    dcp::v1::CancelJobResponse* response,
    google::protobuf::Closure* done) {

    brpc::ClosureGuard doneGuard(done);
    brpc::Controller* cntl = static_cast<brpc::Controller*>(controller);

    if (!m_jobRuntime) {
        response->set_code(500);
        response->set_message("Master service not initialized");
        return;
    }

    std::string jobId = request->job_id();
    if (jobId.empty()) {
        response->set_code(static_cast<int>(ErrorCode::kInvalidArgument));
        response->set_message("job_id is required");
        response->set_accepted(false);
    } else {
        m_jobRuntime->CancelJob(jobId, response);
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

    auto algorithms = m_jobRuntime->ListAlgorithms();
    response->set_code(0);
    response->set_message("ok");
    for (const auto& pair : algorithms) {
        auto* info = response->add_algorithms();
        info->set_name(pair.first);
        info->set_worker_count(pair.second);
    }
}

}  // namespace dcp
