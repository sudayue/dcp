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
#include <ctime>
#include <memory>

#include <gflags/gflags.h>
#include <bthread/bthread.h>
#include <brpc/closure_guard.h>
#include <brpc/controller.h>
#include <brpc/http_status_code.h>

#include "executor/RpcJobExecutor.h"
#include "JobModel.h"
#include "utils/log.h"
#include "Metrics.h"
#include "plugin_runtime.pb.h"

namespace dcp {

const char* kRestfulMapping =
    "/api/v1/jobs/calculate => Calculate, "
    "/api/v1/jobs/submit => SubmitJob, "
    "/api/v1/jobs/status => QueryJob, "
    "/api/v1/algorithms => ListAlgorithms";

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

void WriteValidationError(dcp::v1::JobResponse* response,
                          brpc::Controller* cntl,
                          ErrorCode err,
                          const std::string& algorithm) {
    response->set_code(static_cast<int>(err));
    if (err == ErrorCode::kNotFound) {
        response->set_message("no worker supports algorithm: " + algorithm);
    } else if (algorithm.empty()) {
        response->set_message("algorithm is required");
    } else {
        response->set_message("input_payload is required");
    }
    if (cntl && cntl->has_http_request()) {
        cntl->http_response().set_status_code(ErrorCodeToHttpStatus(response->code()));
    }
}

// SyncResult：同步作业结果容器。shared_ptr 管理生命周期，回调与等待方可跨线程安全访问。
struct SyncResult {
    SyncResult() {
        bthread_mutex_init(&m_mutex, nullptr);
        bthread_cond_init(&m_cond, nullptr);
    }
    ~SyncResult() {
        bthread_mutex_destroy(&m_mutex);
        bthread_cond_destroy(&m_cond);
    }

    // 由回调线程调用：写入结果并唤醒等待方
    void SetResult(JobState state,
                   const dcp::plugin::v1::AlgorithmResult& result,
                   const std::string& message) {
        bthread_mutex_lock(&m_mutex);
        m_state = state;
        m_result.CopyFrom(result);
        m_message = message;
        m_ready = true;
        bthread_mutex_unlock(&m_mutex);
        bthread_cond_broadcast(&m_cond);
    }

    // 由等待线程调用：阻塞等待 SetResult，超时返回 false
    bool Wait(int64_t timeoutMs) {
        struct timespec abstime;
        clock_gettime(CLOCK_REALTIME, &abstime);
        abstime.tv_sec += timeoutMs / 1000;
        abstime.tv_nsec += (timeoutMs % 1000) * 1000000;
        if (abstime.tv_nsec >= 1000000000L) {
            abstime.tv_sec += 1;
            abstime.tv_nsec -= 1000000000L;
        }

        bthread_mutex_lock(&m_mutex);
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

// ==================== gflags ====================

DEFINE_string(workers_list, "./config/workers.list", "Path to workers list file");
DEFINE_int32(channel_connect_timeout_ms, 3000, "Dispatch channel connect timeout (ms)");
DEFINE_int32(channel_timeout_ms, 120000, "Dispatch channel RPC timeout (ms)");
DEFINE_int32(channel_max_retry, 3, "Dispatch channel max retry count");
DEFINE_int32(calculate_timeout_ms, 120000, "Calculate sync wait timeout (ms)");
// 默认值 100 须与 AppConfig.h::MasterConfig::maxCompletedJobs 保持一致
DEFINE_int32(max_completed_jobs, 100, "Maximum completed jobs to keep in memory (0=unlimited)");

// ==================== 构造/析构 ====================

MasterServiceImpl::MasterServiceImpl()
    : m_jobRuntime(std::make_unique<JobRuntime>()),
      m_jobDispatcher(std::make_unique<JobDispatcher>(m_jobRuntime.get())) {
}

void MasterServiceImpl::SetExecutor(std::unique_ptr<JobExecutor> executor) {
    m_jobDispatcher->SetExecutor(std::move(executor));
    if (m_jobDispatcher->GetExecutor()) {
        m_runMode = RunMode::kStandalone;
    }
}

void MasterServiceImpl::SetMaxCompletedJobs(size_t maxJobs) {
    m_jobRuntime->SetMaxCompletedJobs(maxJobs);
}

bool MasterServiceImpl::Init() {
    return Init(FLAGS_workers_list);
}

bool MasterServiceImpl::EnsureWorkerListFile(const std::string& workerListPath) {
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

bool MasterServiceImpl::Init(const std::string& workerListPath) {
    if (!m_jobRuntime->Init()) {
        ERRLOG("Failed to initialize JobRuntime");
        return false;
    }

    if (!EnsureWorkerListFile(workerListPath)) {
        return false;
    }

    m_workerRegistry = std::make_unique<FileWorkerRegistry>(workerListPath);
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

ErrorCode MasterServiceImpl::ValidateJobRequest(const std::string& algorithm,
                                                 const std::string& inputPayload) {
    if (algorithm.empty()) return ErrorCode::kInvalidArgument;
    if (inputPayload.empty()) return ErrorCode::kInvalidArgument;

    auto* executor = m_jobDispatcher->GetExecutor();
    if (executor && !executor->HasAlgorithm(algorithm)) return ErrorCode::kNotFound;

    return ErrorCode::kOk;
}

ErrorCode MasterServiceImpl::DispatchJob(const std::string& algorithm,
                                         const std::string& inputPayload,
                                         std::string* jobId) {
    ErrorCode err = ValidateJobRequest(algorithm, inputPayload);
    if (err != ErrorCode::kOk) return err;

    dcp::v1::JobResponse submitResp;
    m_jobRuntime->CreateJob(algorithm, inputPayload, &submitResp);
    if (submitResp.code() != 0) {
        // CreateJob 目前只返回 0（成功），此分支为防御性代码
        return ErrorCode::kInternal;
    }

    *jobId = submitResp.job_id();
    m_jobDispatcher->DispatchAsync(*jobId, algorithm, inputPayload);

    metrics::jobSubmitted << 1;
    metrics::jobRunningCount.set_value(
        static_cast<int64_t>(m_jobRuntime->GetJobCount()) -
        static_cast<int64_t>(m_jobRuntime->GetCompletedJobCount()));

    return ErrorCode::kOk;
}

void MasterServiceImpl::SubmitJob(const std::string& algorithm,
                                  const std::string& inputPayload,
                                  dcp::v1::JobResponse* response) {
    std::string jobId;
    ErrorCode err = DispatchJob(algorithm, inputPayload, &jobId);
    if (err != ErrorCode::kOk) {
        WriteValidationError(response, nullptr, err, algorithm);
        response->set_status("REJECTED");
        return;
    }
    response->set_code(0);
    response->set_message("ok");
    response->set_job_id(jobId);
    response->set_status("RUNNING");
}

// ==================== WorkerSchedulerApi 实现 ====================

void MasterServiceImpl::RegisterWorker(const dcp::v1::RegisterWorkerRequest& request,
                                       dcp::v1::RegisterWorkerResponse* response) {
    if (request.endpoint().empty()) {
        response->set_code(static_cast<int>(ErrorCode::kInvalidArgument));
        response->set_message("endpoint is required");
        return;
    }

    std::vector<std::string> algorithms;
    algorithms.reserve(request.supported_algorithms_size());
    for (int i = 0; i < request.supported_algorithms_size(); ++i) {
        algorithms.push_back(request.supported_algorithms(i));
    }

    if (!m_workerRegistry->Register(request.endpoint(), algorithms)) {
        response->set_code(static_cast<int>(ErrorCode::kInvalidArgument));
        response->set_message("registration failed (check algorithm names)");
        return;
    }

    response->set_code(0);
    response->set_message("ok");
    response->set_detected_endpoint(request.endpoint());

    for (int i = 0; i < request.supported_algorithms_size(); ++i) {
        m_channelManager->EnsureAlgorithmChannel(request.supported_algorithms(i));
    }
    metrics::workerCount.set_value(static_cast<int64_t>(m_workerRegistry->GetWorkerCount()));
}

void MasterServiceImpl::UnregisterWorker(const dcp::v1::UnregisterWorkerRequest& request,
                                         dcp::v1::UnregisterWorkerResponse* response) {
    if (request.endpoint().empty()) {
        response->set_code(static_cast<int>(ErrorCode::kInvalidArgument));
        response->set_message("endpoint is required");
        return;
    }

    if (!m_workerRegistry->Unregister(request.endpoint())) {
        response->set_code(static_cast<int>(ErrorCode::kNotFound));
        response->set_message("worker not found");
        return;
    }

    response->set_code(0);
    response->set_message("ok");
    metrics::workerCount.set_value(static_cast<int64_t>(m_workerRegistry->GetWorkerCount()));
    INFOLOG("Worker unregistered: endpoint=%s", request.endpoint().c_str());
}

// ==================== RPC 接口实现 ====================

void MasterServiceImpl::SubmitJob(
    google::protobuf::RpcController* controller,
    const dcp::v1::JobRequest* request,
    dcp::v1::JobResponse* response,
    google::protobuf::Closure* done) {

    brpc::ClosureGuard doneGuard(done);
    brpc::Controller* cntl = static_cast<brpc::Controller*>(controller);

    std::string jobId;
    ErrorCode err = DispatchJob(request->algorithm(), request->input_payload(), &jobId);
    if (err != ErrorCode::kOk) {
        WriteValidationError(response, cntl, err, request->algorithm());
        return;
    }

    response->set_code(0);
    response->set_message("ok");
    response->set_job_id(jobId);
    response->set_status("RUNNING");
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
    const dcp::v1::JobRequest* request,
    dcp::v1::JobResponse* response,
    google::protobuf::Closure* done) {

    brpc::ClosureGuard doneGuard(done);
    brpc::Controller* cntl = static_cast<brpc::Controller*>(controller);

    ErrorCode validationErr = ValidateJobRequest(request->algorithm(), request->input_payload());
    if (validationErr != ErrorCode::kOk) {
        WriteValidationError(response, cntl, validationErr, request->algorithm());
        return;
    }

    std::string jobId;
    auto syncResult = std::make_shared<SyncResult>();

    m_jobRuntime->CreateJobSync(request->algorithm(), request->input_payload(), &jobId,
        [syncResult](JobState state, const dcp::plugin::v1::AlgorithmResult& result, const std::string& message) {
            syncResult->SetResult(state, result, message);
        });

    m_jobDispatcher->DispatchAsync(jobId, request->algorithm(), request->input_payload());

    metrics::jobSubmitted << 1;
    metrics::jobRunningCount.set_value(
        static_cast<int64_t>(m_jobRuntime->GetJobCount()) -
        static_cast<int64_t>(m_jobRuntime->GetCompletedJobCount()));

    bool completed = syncResult->Wait(FLAGS_calculate_timeout_ms);

    if (!completed) {
        response->set_code(static_cast<int>(ErrorCode::kTimeout));
        response->set_message("calculate timeout");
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

    if (cntl->has_http_request() && response->code() != 0) {
        cntl->http_response().set_status_code(ErrorCodeToHttpStatus(response->code()));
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
        auto algorithms = m_workerRegistry->ListAlgorithms();
        for (const auto& pair : algorithms) {
            auto* info = response->add_algorithms();
            info->set_name(pair.first);
            info->set_worker_count(pair.second);
        }
    }
}

}  // namespace dcp
