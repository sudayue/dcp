/**
 * @file service/MasterServiceImpl.cpp
 * @brief Master 统一服务实现
 *
 * 同时支持北向 HTTP API 和南向 RPC API，整合作业管理、任务分发、Worker 注册等核心逻辑。
 */

#include "service/MasterServiceImpl.h"

#include <memory>

#include <bthread/bthread.h>
#include <brpc/channel.h>
#include <brpc/closure_guard.h>
#include <brpc/controller.h>
#include <brpc/http_status_code.h>
#include <butil/logging.h>
#include <nlohmann/json.hpp>

#include "error/ErrorCode.h"
#include "model/JobModel.h"
#include "policy/ShardPolicy.h"

namespace dcp {

namespace {

bool StartsWith(const std::string& text, const std::string& prefix) {
    return text.size() >= prefix.size() && text.compare(0, prefix.size(), prefix) == 0;
}

std::string TrimSlash(const std::string& text) {
    std::size_t begin = 0;
    while (begin < text.size() && text[begin] == '/') ++begin;
    std::size_t end = text.size();
    while (end > begin && text[end - 1] == '/') --end;
    return text.substr(begin, end - begin);
}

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

// ==================== 构造/析构 ====================

MasterServiceImpl::MasterServiceImpl(
    const std::string& outputDir,
    int retentionHours,
    const DispatchChannelOptions* channelOpts)
    : m_jobRuntime(std::make_unique<JobRuntime>()),
      m_resultCleanup(outputDir, retentionHours) {
    if (!m_jobRuntime->Init("./config/workers.list")) {
        LOG(ERROR) << "Failed to initialize JobRuntime: ./config/workers.list";
    }

    DispatchChannelOptions opts;
    if (channelOpts != nullptr) {
        opts = *channelOpts;
    }
    if (!InitChannel("./config/workers.list", "rr",
                    opts.connectTimeoutMs, opts.timeoutMs, opts.maxRetry)) {
        LOG(ERROR) << "Failed to initialize dispatch channel";
    }
    LOG(INFO) << "MasterServiceImpl started";
}

MasterServiceImpl::MasterServiceImpl(const DispatchChannelOptions* channelOpts)
    : MasterServiceImpl("./outputs", 24, channelOpts) {}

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
                                      const std::string& requestId,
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

    m_jobRuntime->CreateJob(requestId, shardPayloads, response);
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

void MasterServiceImpl::QueryJob(const std::string& jobId, dcp::v1::QueryJobResponse* response) {
    if (jobId.empty()) {
        response->set_code(static_cast<int>(ErrorCode::kInvalidArgument));
        response->set_message("job_id is required");
        return;
    }
    m_jobRuntime->QueryJob(jobId, response);
}

void MasterServiceImpl::CancelJob(const std::string& jobId, const std::string& reason,
                                      dcp::v1::CancelJobResponse* response) {
    (void)reason;
    if (jobId.empty()) {
        response->set_code(static_cast<int>(ErrorCode::kInvalidArgument));
        response->set_message("job_id is required");
        response->set_accepted(false);
        return;
    }
    m_jobRuntime->CancelJob(jobId, response);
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

    std::string requestId;
    if (request->has_request_id() && !request->request_id().empty()) {
        requestId = request->request_id();
    } else if (cntl->has_http_request()) {
        const std::string* header = cntl->http_request().GetHeader("X-Request-Id");
        if (header != nullptr && !header->empty()) {
            requestId = *header;
        }
    }

    SubmitJob(request->input_payload(), requestId, response);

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
    if (cntl->has_http_request() && jobId.empty()) {
        const std::string path = cntl->http_request().uri().path();
        const std::string prefix = "/api/v1/jobs/";
        if (StartsWith(path, prefix)) {
            jobId = TrimSlash(path.substr(prefix.size()));
        }
    }

    QueryJob(jobId, response);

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

    CancelJob(request->job_id(), request->reason(), response);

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
