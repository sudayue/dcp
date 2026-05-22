/**
 * @file service/MasterServiceImpl.cpp
 * @brief Master 统一服务实现
 *
 * HTTP/RPC 适配层，核心业务委托：
 * - 作业分发 → JobDispatcher
 * - 结果持久化 → ResultPersister
 * - 作业/Worker 状态 → JobRuntime
 */

#include "MasterServiceImpl.h"

#include <memory>

#include <gflags/gflags.h>
#include <bthread/bthread.h>
#include <brpc/closure_guard.h>
#include <brpc/controller.h>
#include <brpc/http_status_code.h>

#include "executor/RpcJobExecutor.h"
#include "model/JobModel.h"
#include "utils/log.h"
#include "Metrics.h"
#include "plugin_runtime.pb.h"

namespace dcp {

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
      m_workerRegistry(std::make_unique<FileWorkerRegistry>("")),
      m_jobDispatcher(std::make_unique<JobDispatcher>(m_jobRuntime.get())),
      m_channelManager(std::make_unique<DispatchChannelManager>(channelOpts, m_workerRegistry.get())),
      m_resultCleanup(FLAGS_master_output_dir, FLAGS_master_retention_hours) {
    m_jobRuntime->SetWorkerRegistry(m_workerRegistry.get());
}

void MasterServiceImpl::SetExecutor(std::unique_ptr<JobExecutor> executor) {
    m_jobDispatcher->SetExecutor(std::move(executor));
    if (m_jobDispatcher->GetExecutor()) {
        m_runMode = RunMode::kStandalone;
    }
}

void MasterServiceImpl::SetOutputDir(const std::string& outputDir) {
    m_outputDir = outputDir;
    m_jobDispatcher->SetOutputDir(outputDir);
}

bool MasterServiceImpl::Init() {
    return Init(FLAGS_workers_list);
}

bool MasterServiceImpl::Init(const std::string& workerListPath) {
    if (!m_jobRuntime->Init(workerListPath)) {
        ERRLOG("Failed to initialize JobRuntime: %s", workerListPath.c_str());
        return false;
    }

    // 重新创建 FileWorkerRegistry（使用正确的路径）
    m_workerRegistry = std::make_unique<FileWorkerRegistry>(workerListPath);
    m_jobRuntime->SetWorkerRegistry(m_workerRegistry.get());
    m_channelManager = std::make_unique<DispatchChannelManager>(
        DispatchChannelOptions{
            FLAGS_channel_connect_timeout_ms,
            FLAGS_channel_timeout_ms,
            FLAGS_channel_max_retry
        }, m_workerRegistry.get());

    m_jobRuntime->SetMaxCompletedJobs(static_cast<size_t>(FLAGS_max_completed_jobs));

    if (m_runMode == RunMode::kStandalone) {
        INFOLOG("MasterServiceImpl started in STANDALONE mode (local execution, no RPC)");
        return true;
    }

    if (!m_channelManager->InitDefaultChannel(workerListPath, "rr")) {
        ERRLOG("Failed to initialize dispatch channel");
        return false;
    }

    auto rpcExecutor = std::make_unique<RpcJobExecutor>(
        [this](const std::string& algo) -> brpc::Channel* {
            return m_channelManager->GetChannelForAlgorithm(algo);
        });
    m_jobDispatcher->SetExecutor(std::move(rpcExecutor));
    // 分布式模式设置 executor 后会覆盖 runMode，修正回来
    m_runMode = RunMode::kDistributed;

    INFOLOG("MasterServiceImpl started in DISTRIBUTED mode (RPC dispatch to Workers)");
    return true;
}

MasterServiceImpl::~MasterServiceImpl() {
    m_jobDispatcher.reset();
    INFOLOG("MasterServiceImpl stopped");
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

    // 分布式模式下快速拒绝无 Worker 支持的算法（节省 bthread）
    auto* executor = m_jobDispatcher->GetExecutor();
    if (executor && !executor->HasAlgorithm(algorithm)) {
        response->set_code(static_cast<int>(ErrorCode::kNotFound));
        response->set_message("no worker supports algorithm: " + algorithm);
        response->set_status("REJECTED");
        return;
    }

    m_jobRuntime->CreateJob(algorithm, inputPayload, response);
    if (response->code() != 0) {
        return;
    }

    m_jobDispatcher->DispatchAsync(response->job_id(), algorithm, inputPayload);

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

    std::string algorithm = request->algorithm();

    if (algorithm.empty()) {
        response->set_code(static_cast<int>(ErrorCode::kInvalidArgument));
        response->set_message("algorithm is required");
        if (cntl->has_http_request()) {
            cntl->http_response().set_status_code(ErrorCodeToHttpStatus(response->code()));
        }
        return;
    }

    auto* executor = m_jobDispatcher->GetExecutor();
    if (executor && !executor->HasAlgorithm(algorithm)) {
        response->set_code(static_cast<int>(ErrorCode::kNotFound));
        response->set_message("no worker supports algorithm: " + algorithm);
        if (cntl->has_http_request()) {
            cntl->http_response().set_status_code(ErrorCodeToHttpStatus(response->code()));
        }
        return;
    }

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

    m_jobDispatcher->DispatchAsync(response->job_id(), algorithm, request->input_payload());
}

void MasterServiceImpl::QueryJob(
    google::protobuf::RpcController* controller,
    const dcp::v1::QueryJobRequest* request,
    dcp::v1::QueryJobResponse* response,
    google::protobuf::Closure* done) {

    brpc::ClosureGuard doneGuard(done);
    brpc::Controller* cntl = static_cast<brpc::Controller*>(controller);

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

    std::string algorithm = request->algorithm();
    if (algorithm.empty()) {
        response->set_code(static_cast<int>(ErrorCode::kInvalidArgument));
        response->set_message("algorithm is required");
        return;
    }

    auto* executor = m_jobDispatcher->GetExecutor();
    if (executor && !executor->HasAlgorithm(algorithm)) {
        response->set_code(static_cast<int>(ErrorCode::kNotFound));
        response->set_message("no worker supports algorithm: " + algorithm);
        if (cntl->has_http_request()) {
            cntl->http_response().set_status_code(ErrorCodeToHttpStatus(response->code()));
        }
        return;
    }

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

    m_jobDispatcher->DispatchAsync(jobId, algorithm, request->input_payload());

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

    brpc::ClosureGuard doneGuard(done);

    int retentionHours = request->retention_hours();
    if (retentionHours <= 0)
        retentionHours = 24;
    m_resultCleanup.SetRetentionHours(retentionHours);

    const int deletedCount = m_resultCleanup.Cleanup();
    const uint64_t totalSize = m_resultCleanup.GetTotalSize();

    m_jobRuntime->EvictCompletedJobs();

    response->set_success(true);
    response->set_deleted_count(deletedCount);
    response->set_total_size_bytes(totalSize);
    response->set_retention_hours(retentionHours);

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
    brpc::ClosureGuard doneGuard(done);
    RegisterWorker(*request, response);
}

void MasterServiceImpl::UnregisterWorker(
    google::protobuf::RpcController* controller,
    const dcp::v1::UnregisterWorkerRequest* request,
    dcp::v1::UnregisterWorkerResponse* response,
    google::protobuf::Closure* done) {

    (void)controller;
    brpc::ClosureGuard doneGuard(done);
    UnregisterWorker(*request, response);
}

void MasterServiceImpl::ListAlgorithms(
    google::protobuf::RpcController* controller,
    const dcp::v1::ListAlgorithmsRequest* /*request*/,
    dcp::v1::ListAlgorithmsResponse* response,
    google::protobuf::Closure* done) {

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
        auto algorithms = m_jobRuntime->ListAlgorithms();
        for (const auto& pair : algorithms) {
            auto* info = response->add_algorithms();
            info->set_name(pair.first);
            info->set_worker_count(pair.second);
        }
    }
}

}  // namespace dcp
