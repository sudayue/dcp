/**
 * @file service/MasterServiceImpl.cpp
 * @brief Master 统一服务实现
 *
 * 同时支持北向 HTTP API 和南向 RPC API，整合作业管理、任务分发、Worker 注册等核心逻辑。
 */

#include "service/MasterServiceImpl.h"

#include <memory>

#include <gflags/gflags.h>
#include <bthread/bthread.h>
#include <brpc/channel.h>
#include <brpc/closure_guard.h>
#include <brpc/controller.h>
#include <brpc/http_status_code.h>
#include <butil/logging.h>
#include <nlohmann/json.hpp>

#include "model/JobModel.h"
#include "policy/ShardPolicy.h"

namespace dcp {

namespace {

int ErrorCodeToHttpStatus(int code) {
    switch (static_cast<ErrorCode>(code)) {
        case ErrorCode::kOk:            return brpc::HTTP_STATUS_OK;
        case ErrorCode::kInvalidArgument: return brpc::HTTP_STATUS_BAD_REQUEST;
        case ErrorCode::kNotFound:      return brpc::HTTP_STATUS_NOT_FOUND;
        case ErrorCode::kConflict:      return brpc::HTTP_STATUS_CONFLICT;
        case ErrorCode::kUnavailable:   return brpc::HTTP_STATUS_SERVICE_UNAVAILABLE;
        case ErrorCode::kTimeout:       return brpc::HTTP_STATUS_REQUEST_TIMEOUT;
        case ErrorCode::kInternal:
        default:                        return brpc::HTTP_STATUS_INTERNAL_SERVER_ERROR;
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

// ==================== 构造/析构 ====================

MasterServiceImpl::MasterServiceImpl(const DispatchChannelOptions* channelOpts)
    : m_jobRuntime(std::make_unique<JobRuntime>()),
      m_resultCleanup(FLAGS_master_output_dir, FLAGS_master_retention_hours) {
    if (!m_jobRuntime->Init(FLAGS_workers_list)) {
        LOG(ERROR) << "Failed to initialize JobRuntime: " << FLAGS_workers_list;
    }

    DispatchChannelOptions opts;
    opts.connectTimeoutMs = FLAGS_channel_connect_timeout_ms;
    opts.timeoutMs = FLAGS_channel_timeout_ms;
    opts.maxRetry = FLAGS_channel_max_retry;
    if (channelOpts != nullptr) {
        opts = *channelOpts;
    }
    if (!InitChannel(FLAGS_workers_list, "rr",
                    opts.connectTimeoutMs, opts.timeoutMs, opts.maxRetry)) {
        LOG(ERROR) << "Failed to initialize dispatch channel";
    }
    LOG(INFO) << "MasterServiceImpl started";
}

MasterServiceImpl::~MasterServiceImpl() {
    while (m_runningBthreads.load() > 0) {
        bthread_usleep(1000);
    }
    LOG(INFO) << "MasterServiceImpl stopped";
}

// ==================== Channel 初始化 ====================

bool MasterServiceImpl::InitChannel(const std::string& workerFile, const std::string& loadBalancer,
                                    int connectTimeoutMs, int timeoutMs, int maxRetry) {
    m_channel = std::make_unique<brpc::Channel>();
    brpc::ChannelOptions options;
    options.protocol = "baidu_std";
    options.connection_type = "pooled";
    options.connect_timeout_ms = connectTimeoutMs;
    options.timeout_ms = timeoutMs;
    options.enable_circuit_breaker = true;
    options.max_retry = maxRetry;
    options.hc_option.health_check_path = "/health";
    options.hc_option.health_check_timeout_ms = 500;

    std::string namingService = "file://" + workerFile;
    if (m_channel->Init(namingService.c_str(), loadBalancer.c_str(), &options) != 0) {
        LOG(ERROR) << "Failed to init dispatch channel: " << namingService;
        return false;
    }
    LOG(INFO) << "Dispatch channel initialized: naming_service=" << namingService
              << ", load_balancer=" << loadBalancer;
    return true;
}

// ==================== 任务分发 ====================

void* MasterServiceImpl::TaskRoutine(void* arg) {
    std::unique_ptr<TaskDispatchCtx> ctx(static_cast<TaskDispatchCtx*>(arg));
    if (ctx == nullptr || ctx->self == nullptr) {
        return nullptr;
    }

    brpc::Controller cntl;
    dcp::v1::ExecuteTaskRequest req;
    dcp::v1::ExecuteTaskResponse resp;
    req.set_task_id(ctx->taskId);
    req.set_job_id(ctx->jobId);
    req.set_payload_json(ctx->payloadJson);

    dcp::v1::WorkerService_Stub stub(ctx->channel);
    stub.ExecuteTask(&cntl, &req, &resp, nullptr);

    bool ok = !cntl.Failed() && resp.success();
    ctx->self->m_jobRuntime->CompleteTask(
        ctx->taskId, ok,
        ok ? resp.result_ref() : "",
        ok ? resp.result_message() : cntl.ErrorText());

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

void MasterServiceImpl::SubmitJob(const std::string& inputPayload,
                                      dcp::v1::SubmitJobResponse* response) {
    std::string errorMsg;
    if (!ValidateInputPayload(inputPayload, &errorMsg)) {
        response->set_code(static_cast<int>(ErrorCode::kInvalidArgument));
        response->set_message(errorMsg);
        response->set_status("REJECTED");
        return;
    }

    std::vector<std::string> shardPayloads;
    try {
        auto baseConfig = nlohmann::json::parse(inputPayload);

        std::vector<double> freqs, srcDepths, angles;
        std::vector<std::string> strategyTypes;
        std::vector<std::string> rangeStrs;

        if (baseConfig.contains("freqs") && baseConfig["freqs"].is_array()) {
            for (const auto& v : baseConfig["freqs"]) {
                if (v.is_number()) freqs.push_back(v.get<double>());
            }
            if (!freqs.empty()) {
                strategyTypes.push_back("frequency");
                std::string rangeStr;
                for (size_t i = 0; i < freqs.size(); ++i) {
                    if (i > 0) rangeStr += ",";
                    rangeStr += std::to_string(freqs[i]);
                }
                rangeStrs.push_back(rangeStr);
            }
        }

        if (baseConfig.contains("srcDepths") && baseConfig["srcDepths"].is_array()) {
            for (const auto& v : baseConfig["srcDepths"]) {
                if (v.is_number()) srcDepths.push_back(v.get<double>());
            }
            if (!srcDepths.empty()) {
                strategyTypes.push_back("sourceDepth");
                std::string rangeStr;
                for (size_t i = 0; i < srcDepths.size(); ++i) {
                    if (i > 0) rangeStr += ",";
                    rangeStr += std::to_string(srcDepths[i]);
                }
                rangeStrs.push_back(rangeStr);
            }
        }

        if (baseConfig.contains("angles") && baseConfig["angles"].is_array()) {
            for (const auto& v : baseConfig["angles"]) {
                if (v.is_number()) angles.push_back(v.get<double>());
            }
            if (!angles.empty()) {
                strategyTypes.push_back("angle");
                std::string rangeStr;
                for (size_t i = 0; i < angles.size(); ++i) {
                    if (i > 0) rangeStr += ",";
                    rangeStr += std::to_string(angles[i]);
                }
                rangeStrs.push_back(rangeStr);
            }
        }

        ShardStrategy shardStrategy;
        if (strategyTypes.size() > 1) {
            shardStrategy = ShardStrategyProcessor::ParseStrategies(strategyTypes, rangeStrs, 1);
        } else if (strategyTypes.size() == 1) {
            shardStrategy = ShardStrategyProcessor::ParseStrategy(strategyTypes[0], rangeStrs[0], 1);
        }

        if (!shardStrategy.strategies.empty()) {
            auto shardConfigs = ShardStrategyProcessor::GenerateShards(shardStrategy, baseConfig, 1);
            for (auto& shard : shardConfigs) {
                shardPayloads.push_back(shard.dump());
            }
        }
    } catch (const std::exception&) {
    }

    if (shardPayloads.empty()) {
        shardPayloads.push_back(inputPayload);
    }

    m_jobRuntime->CreateJob(shardPayloads, response);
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
        ctx->channel = m_channel.get();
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
}

void MasterServiceImpl::UnregisterWorker(const dcp::v1::UnregisterWorkerRequest& request,
                                         dcp::v1::UnregisterWorkerResponse* response) {
    if (request.endpoint().empty()) {
        response->set_code(static_cast<int>(ErrorCode::kInvalidArgument));
        response->set_message("endpoint is required");
        return;
    }
    m_jobRuntime->UnregisterWorker(request, response);
    LOG(INFO) << "Worker unregistered: endpoint=" << request.endpoint();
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

    SubmitJob(request->input_payload(), response);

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

    brpc::ClosureGuard doneGuard(done);
    brpc::Controller* cntl = static_cast<brpc::Controller*>(controller);

    int retentionHours = request->retention_hours();
    if (retentionHours > 0) {
        m_resultCleanup.SetRetentionHours(retentionHours);
    } else {
        retentionHours = 24;
    }

    const int deletedCount = m_resultCleanup.Cleanup();
    const uint64_t totalSize = m_resultCleanup.GetTotalSize();

    response->set_success(true);
    response->set_deleted_count(deletedCount);
    response->set_total_size_bytes(totalSize);
    response->set_retention_hours(retentionHours);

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

}  // namespace dcp
