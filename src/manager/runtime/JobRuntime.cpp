/**
 * @file JobRuntime.cpp
 * @brief 作业运行时管理实现
 *
 * 统一管理 Job/Task/Worker 的运行时状态。
 * 时间单位统一为秒。
 */

#include "runtime/JobRuntime.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>

#include <butil/logging.h>
#include <butil/time.h>

#include "error/ErrorCode.h"
#include "id/IdGenerator.h"

namespace dcp {

namespace {
constexpr std::size_t kJobIdLength = 16;
constexpr uint32_t kScanIntervalSec = 1;
}

// ==================== 构造/析构 ====================

JobRuntime::JobRuntime(const std::function<uint64_t()>& nowSecProvider) {
    m_nowSecProvider = nowSecProvider
        ? nowSecProvider
        : std::function<uint64_t()>([]() { return JobRuntime::DefaultNowSec(); });
}

JobRuntime::~JobRuntime() {
    StopBackgroundScan();
}

bool JobRuntime::Init(const std::string& workerListPath) {
    m_workerListPath = workerListPath;

    // 确保目录存在
    if (!EnsureDirectoryExists(workerListPath)) {
        LOG(ERROR) << "Failed to create directory for worker list: " << workerListPath;
        return false;
    }

    // 创建空文件（如果不存在）
    {
        std::ofstream file(workerListPath, std::ios::app);
        if (!file.is_open()) {
            LOG(ERROR) << "Failed to create worker list file: " << workerListPath;
            return false;
        }
    }

    StartBackgroundScan();
    LOG(INFO) << "JobRuntime initialized: worker_list=" << workerListPath;
    return true;
}

// ==================== 时间回调 ====================

uint64_t JobRuntime::DefaultNowSec() {
    const auto now = std::chrono::steady_clock::now();
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::seconds>(now.time_since_epoch()).count());
}

// ==================== 后台扫描 ====================

void JobRuntime::StartBackgroundScan() {
    if (m_running.exchange(true)) {
        return;
    }
    ScheduleNextScan();
}

void JobRuntime::StopBackgroundScan() {
    if (!m_running.exchange(false)) {
        return;
    }
    if (m_scanTimerId != 0) {
        bthread_timer_del(m_scanTimerId);
        m_scanTimerId = 0;
    }
}

void JobRuntime::OnScanTimerWrapper(void* arg) {
    auto* self = static_cast<JobRuntime*>(arg);
    if (!self->m_running.load()) return;

    self->DoBackgroundScan();

    if (self->m_running.load()) {
        self->ScheduleNextScan();
    }
}

void JobRuntime::ScheduleNextScan() {
    timespec ts = butil::seconds_from_now(kScanIntervalSec);
    int rc = bthread_timer_add(&m_scanTimerId, ts, &JobRuntime::OnScanTimerWrapper, this);
    if (rc != 0) {
        LOG(ERROR) << "Failed to schedule background scan timer: " << rc;
    }
}

void JobRuntime::DoBackgroundScan() {
    // 1. 回收过期任务
    {
        std::unique_lock<std::shared_mutex> lock(m_jobRwMutex);
        RecoverExpiredTasksLocked();
    }

    // 2. 清理离线 Worker
    auto offlineEndpoints = GetOfflineWorkerEndpointsLocked();
    for (const auto& endpoint : offlineEndpoints) {
        LOG(WARNING) << "Removing offline worker: " << endpoint;
        RemoveWorkerFromFile(endpoint);
        std::unique_lock<std::shared_mutex> lock(m_workerRwMutex);
        m_workerMap.erase(endpoint);
    }
}

// ==================== Job/Task 操作 ====================

void JobRuntime::CreateJob(
    const std::string& requestId,
    const std::vector<std::string>& shardPayloads,
    dcp::v1::SubmitJobResponse* response) {

    std::unique_lock<std::shared_mutex> lock(m_jobRwMutex);

    const std::string jobId = GenerateJobIdLocked();

    JobRecord job;
    job.jobId = jobId;
    job.requestId = requestId;
    job.status = JobStatus::kPending;
    job.taskSuccess = 0;
    job.taskFailed = 0;
    job.taskCanceled = 0;
    job.resultRef = "";
    job.taskTotal = static_cast<int>(shardPayloads.size());

    for (size_t i = 0; i < shardPayloads.size(); ++i) {
        const std::string taskId = GenerateTaskIdLocked();
        job.taskIds.push_back(taskId);

        TaskRecord task;
        task.taskId = taskId;
        task.jobId = jobId;
        task.algorithm = "bellhop-tl";
        task.payloadRef = "inline://" + taskId;
        task.payloadJson = shardPayloads[i];
        task.leasedWorkerId = "";
        task.status = TaskStatus::kPending;
        task.attempt = 0;
        task.errorCode = 0;
        task.resultRef = "";
        task.message = "";

        m_taskMap[taskId] = task;
        m_pendingTaskQueue.push_back(taskId);
    }

    m_jobMap[jobId] = job;

    response->set_code(0);
    response->set_job_id(jobId);
    response->set_status("ACCEPTED");
}

void JobRuntime::QueryJob(
    const std::string& jobId,
    dcp::v1::QueryJobResponse* response) {

    std::shared_lock<std::shared_mutex> lock(m_jobRwMutex);

    auto iter = m_jobMap.find(jobId);
    if (iter == m_jobMap.end()) {
        response->set_code(static_cast<int>(ErrorCode::kNotFound));
        response->set_message("job_id not found");
        return;
    }

    const JobRecord& job = iter->second;

    response->set_code(0);
    response->set_found(true);
    response->set_job_id(job.jobId);
    response->set_status(JobStatusToString(job.status));
    response->set_task_total(job.taskTotal);
    response->set_task_success(job.taskSuccess);
    response->set_task_failed(job.taskFailed);
    response->set_result_ref(job.resultRef);

    if (job.taskTotal > 0) {
        response->set_progress(
            static_cast<double>(job.taskSuccess + job.taskFailed + job.taskCanceled)
            * 100.0 / static_cast<double>(job.taskTotal));
    } else {
        response->set_progress(0.0);
    }

    for (const auto& taskId : job.taskIds) {
        auto taskIter = m_taskMap.find(taskId);
        if (taskIter == m_taskMap.end()) continue;

        const TaskRecord& task = taskIter->second;
        auto* info = response->add_tasks();
        info->set_task_id(task.taskId);
        info->set_status(TaskStatusToString(task.status));
        info->set_result_ref(task.resultRef);
        info->set_message(task.message);
    }
}

void JobRuntime::CancelJob(
    const std::string& jobId,
    dcp::v1::CancelJobResponse* response) {

    std::unique_lock<std::shared_mutex> lock(m_jobRwMutex);

    auto jobIter = m_jobMap.find(jobId);
    if (jobIter == m_jobMap.end()) {
        response->set_code(static_cast<int>(ErrorCode::kNotFound));
        response->set_message("job not found");
        return;
    }

    JobRecord& job = jobIter->second;

    if (job.status == JobStatus::kSuccess ||
        job.status == JobStatus::kFailed ||
        job.status == JobStatus::kCanceled) {
        response->set_code(static_cast<int>(ErrorCode::kConflict));
        response->set_message("job is already in terminal state");
        response->set_accepted(false);
        return;
    }

    job.status = JobStatus::kCanceling;
    int canceledCount = 0;
    int runningCount = 0;

    for (const auto& tid : job.taskIds) {
        auto taskIter = m_taskMap.find(tid);
        if (taskIter == m_taskMap.end()) continue;
        TaskRecord& task = taskIter->second;
        switch (task.status) {
            case TaskStatus::kPending:
                task.status = TaskStatus::kCanceled;
                task.reportedAttempts.clear();
                canceledCount++;
                break;
            case TaskStatus::kRunning:
                task.status = TaskStatus::kCanceling;
                runningCount++;
                break;
            default:
                break;
        }
    }

    RemovePendingTasksByJobIdLocked(jobId);
    if (runningCount == 0) {
        job.status = JobStatus::kCanceled;
    }
    RecalculateJobLocked(jobId);

    response->set_code(0);
    response->set_accepted(true);
    response->set_canceled_task_count(canceledCount);
    response->set_running_task_count(runningCount);
}

void JobRuntime::SetTaskRunning(const std::string& taskId) {
    std::unique_lock<std::shared_mutex> lock(m_jobRwMutex);
    SetTaskRunningLocked(taskId);
}

void JobRuntime::SetTaskRunningLocked(const std::string& taskId) {
    auto taskIter = m_taskMap.find(taskId);
    if (taskIter == m_taskMap.end()) {
        LOG(WARNING) << "SetTaskRunning: task not found: " << taskId;
        return;
    }

    TaskRecord& task = taskIter->second;
    if (task.status != TaskStatus::kPending) {
        LOG(WARNING) << "SetTaskRunning: task is not PENDING: " << taskId;
        return;
    }

    task.status = TaskStatus::kRunning;
    task.leaseDeadlineSec = m_nowSecProvider() + m_leaseTimeoutSec;

    auto queueIt = std::find(m_pendingTaskQueue.begin(), m_pendingTaskQueue.end(), taskId);
    if (queueIt != m_pendingTaskQueue.end()) {
        m_pendingTaskQueue.erase(queueIt);
    }

    auto jobIter = m_jobMap.find(task.jobId);
    if (jobIter != m_jobMap.end() && jobIter->second.status == JobStatus::kPending) {
        jobIter->second.status = JobStatus::kRunning;
    }

    LOG(INFO) << "Task set to RUNNING: " << taskId;
}

std::string JobRuntime::GetTaskPayload(const std::string& taskId) const {
    std::shared_lock<std::shared_mutex> lock(m_jobRwMutex);
    auto iter = m_taskMap.find(taskId);
    if (iter == m_taskMap.end()) {
        return "";
    }
    return iter->second.payloadJson;
}

void JobRuntime::ReportTaskResult(
    const dcp::v1::ReportResultRequest& request,
    dcp::v1::ReportResultResponse* response) {

    std::unique_lock<std::shared_mutex> lock(m_jobRwMutex);

    auto taskIter = m_taskMap.find(request.task_id());
    if (taskIter == m_taskMap.end()) {
        response->set_code(static_cast<int>(ErrorCode::kNotFound));
        response->set_message("task_id not found");
        return;
    }

    TaskRecord& task = taskIter->second;

    if (task.status == TaskStatus::kCanceling) {
        task.status = TaskStatus::kCanceled;
        task.reportedAttempts.clear();
        RecalculateJobLocked(task.jobId);
        response->set_code(0);
        response->set_message("ok");
        return;
    }

    if (task.status == TaskStatus::kSuccess || task.status == TaskStatus::kFailed ||
        task.status == TaskStatus::kCanceled) {
        response->set_code(0);
        response->set_message("ok (already terminal)");
        return;
    }

    if (task.status != TaskStatus::kRunning) {
        response->set_code(static_cast<int>(ErrorCode::kConflict));
        response->set_message("task is not in RUNNING state");
        return;
    }

    if (request.success()) {
        task.status = TaskStatus::kSuccess;
        task.resultRef = request.result_ref();
        task.reportedAttempts.clear();
    } else {
        if (m_retryPolicy.CanRetry(task.attempt) && task.attempt < task.maxRetry) {
            task.status = TaskStatus::kPending;
            task.attempt++;
            task.nextRetryTimeSec = m_nowSecProvider() + m_retryPolicy.NextRetryDelayMs(task.attempt) / 1000;
            task.leasedWorkerId = "";
            task.leaseDeadlineSec = 0;
            m_pendingTaskQueue.push_back(task.taskId);
        } else {
            task.status = TaskStatus::kFailed;
            task.reportedAttempts.clear();
        }
        task.errorCode = 0;
        task.message = request.message();
    }

    RecalculateJobLocked(task.jobId);
    response->set_code(0);
    response->set_message("ok");
}

// ==================== Worker 操作 ====================

void JobRuntime::RegisterWorker(
    const dcp::v1::RegisterWorkerRequest& request,
    dcp::v1::RegisterWorkerResponse* response) {

    const std::string& endpoint = request.endpoint();

    {
        std::unique_lock<std::shared_mutex> lock(m_workerRwMutex);

        auto iter = m_workerMap.find(endpoint);
        if (iter != m_workerMap.end()) {
            iter->second.online = true;
            iter->second.lastHeartbeatSec = m_nowSecProvider();
            response->set_code(0);
            response->set_message("ok");
            response->set_detected_endpoint(endpoint);
            LOG(INFO) << "Worker re-registered: endpoint=" << endpoint;
            return;
        }

        WorkerRecord worker;
        worker.endpoint = endpoint;
        worker.online = true;
        worker.runningTaskCount = 0;
        worker.idleSlotCount = 0;
        worker.lastHeartbeatSec = m_nowSecProvider();
        m_workerMap[endpoint] = worker;
    }

    AddWorkerToFile(endpoint);

    response->set_code(0);
    response->set_message("ok");
    response->set_detected_endpoint(endpoint);
    LOG(INFO) << "Worker registered: endpoint=" << endpoint;
}

void JobRuntime::Heartbeat(
    const dcp::v1::HeartbeatRequest& request,
    dcp::v1::HeartbeatResponse* response) {

    std::unique_lock<std::shared_mutex> lock(m_workerRwMutex);

    auto iter = m_workerMap.find(request.endpoint());
    if (iter == m_workerMap.end()) {
        response->set_code(static_cast<int>(ErrorCode::kNotFound));
        response->set_message("worker not found");
        return;
    }

    iter->second.lastHeartbeatSec = m_nowSecProvider();
    iter->second.online = true;
    response->set_code(0);
    response->set_message("ok");
}

void JobRuntime::UnregisterWorker(
    const dcp::v1::UnregisterWorkerRequest& request,
    dcp::v1::UnregisterWorkerResponse* response) {

    {
        std::unique_lock<std::shared_mutex> lock(m_workerRwMutex);

        auto iter = m_workerMap.find(request.endpoint());
        if (iter == m_workerMap.end()) {
            response->set_code(static_cast<int>(ErrorCode::kNotFound));
            response->set_message("worker not found");
            return;
        }
        m_workerMap.erase(iter);
    }

    RemoveWorkerFromFile(request.endpoint());

    response->set_code(0);
    response->set_message("ok");
    LOG(INFO) << "Worker unregistered: endpoint=" << request.endpoint();
}

bool JobRuntime::QueryWorker(const std::string& endpoint, WorkerSnapshot* out) {
    std::shared_lock<std::shared_mutex> lock(m_workerRwMutex);

    auto iter = m_workerMap.find(endpoint);
    if (iter == m_workerMap.end()) return false;

    const WorkerRecord& w = iter->second;
    uint64_t nowSec = m_nowSecProvider();
    out->endpoint = w.endpoint;
    out->online = w.online && (nowSec - w.lastHeartbeatSec < m_heartbeatTimeoutSec);
    out->runningTaskCount = w.runningTaskCount;
    out->idleSlotCount = w.idleSlotCount;
    out->lastHeartbeatMs = w.lastHeartbeatSec * 1000;
    return true;
}

std::vector<WorkerSnapshot> JobRuntime::GetOnlineWorkerSnapshots() {
    std::shared_lock<std::shared_mutex> lock(m_workerRwMutex);
    std::vector<WorkerSnapshot> snapshots;
    uint64_t nowSec = m_nowSecProvider();
    for (const auto& [ep, w] : m_workerMap) {
        bool isOnline = w.online && (nowSec - w.lastHeartbeatSec < m_heartbeatTimeoutSec);
        if (isOnline) {
            snapshots.push_back(ToWorkerSnapshotLocked(w));
        }
    }
    return snapshots;
}

// ==================== 配置 ====================

void JobRuntime::SetRetryPolicy(const RetryPolicy& policy) {
    m_retryPolicy = policy;
}

// ==================== 内部方法 ====================

std::string JobRuntime::GenerateJobIdLocked() {
    for (;;) {
        const std::string jobId = GenerateRandomAlphaNumericId(kJobIdLength);
        if (m_jobMap.find(jobId) == m_jobMap.end()) return jobId;
    }
}

std::string JobRuntime::GenerateTaskIdLocked() {
    for (;;) {
        const std::string taskId = GenerateRandomAlphaNumericId(kJobIdLength);
        if (m_taskMap.find(taskId) == m_taskMap.end()) return taskId;
    }
}

void JobRuntime::RecalculateJobLocked(const std::string& jobId) {
    auto jobIter = m_jobMap.find(jobId);
    if (jobIter == m_jobMap.end()) return;

    JobRecord& job = jobIter->second;
    int successCount = 0, failedCount = 0, canceledCount = 0;
    int runningCount = 0, cancelingCount = 0;
    std::string firstResultRef;

    for (const auto& tid : job.taskIds) {
        auto taskIter = m_taskMap.find(tid);
        if (taskIter == m_taskMap.end()) continue;
        const TaskRecord& task = taskIter->second;
        switch (task.status) {
            case TaskStatus::kSuccess:
                ++successCount;
                if (firstResultRef.empty()) firstResultRef = task.resultRef;
                break;
            case TaskStatus::kFailed:   ++failedCount; break;
            case TaskStatus::kCanceled: ++canceledCount; break;
            case TaskStatus::kRunning:  ++runningCount; break;
            case TaskStatus::kCanceling: ++cancelingCount; break;
            default: break;
        }
    }

    job.taskTotal = static_cast<int>(job.taskIds.size());
    job.taskSuccess = successCount;
    job.taskFailed = failedCount;
    job.taskCanceled = canceledCount;
    job.resultRef = firstResultRef;

    int terminalCount = successCount + failedCount + canceledCount;
    if (job.taskTotal > 0 && terminalCount == job.taskTotal) {
        if (canceledCount > 0)     job.status = JobStatus::kCanceled;
        else if (failedCount > 0)  job.status = JobStatus::kFailed;
        else                       job.status = JobStatus::kSuccess;
        return;
    }

    if (cancelingCount > 0 || job.status == JobStatus::kCanceling) {
        job.status = JobStatus::kCanceling;
        return;
    }

    job.status = (runningCount > 0) ? JobStatus::kRunning : JobStatus::kPending;
}

void JobRuntime::RemovePendingTasksByJobIdLocked(const std::string& jobId) {
    std::deque<std::string> newQueue;
    for (const auto& tid : m_pendingTaskQueue) {
        auto it = m_taskMap.find(tid);
        if (it != m_taskMap.end() && it->second.jobId != jobId) {
            newQueue.push_back(tid);
        }
    }
    m_pendingTaskQueue = std::move(newQueue);
}

void JobRuntime::RecoverExpiredTasksLocked() {
    uint64_t nowSec = m_nowSecProvider();

    for (auto& [id, task] : m_taskMap) {
        if (task.status == TaskStatus::kCanceling &&
            task.leaseDeadlineSec > 0 && nowSec > task.leaseDeadlineSec) {
            task.status = TaskStatus::kCanceled;
            task.reportedAttempts.clear();
            RecalculateJobLocked(task.jobId);
            continue;
        }

        if (task.status == TaskStatus::kRunning &&
            task.leaseDeadlineSec > 0 && nowSec > task.leaseDeadlineSec) {
            if (m_retryPolicy.CanRetry(task.attempt) && task.attempt < task.maxRetry) {
                task.status = TaskStatus::kPending;
                task.attempt++;
                task.leasedWorkerId = "";
                task.leaseDeadlineSec = 0;
                m_pendingTaskQueue.push_back(task.taskId);
            } else {
                task.status = TaskStatus::kFailed;
                task.message = "lease expired and max retry reached";
            }
            RecalculateJobLocked(task.jobId);
        }
    }
}

// ==================== Worker 文件管理 ====================

void JobRuntime::AddWorkerToFile(const std::string& endpoint) {
    std::lock_guard<std::mutex> lock(m_workerFileMutex);

    if (m_workerListPath.empty()) {
        LOG(ERROR) << "Worker list file not initialized";
        return;
    }

    auto endpoints = ReadWorkerEndpoints();

    if (std::find(endpoints.begin(), endpoints.end(), endpoint) != endpoints.end()) {
        LOG(INFO) << "Worker already in list: " << endpoint;
        return;
    }

    std::ofstream file(m_workerListPath, std::ios::app);
    if (file.is_open()) {
        file << endpoint << "\n";
        file.close();
        LOG(INFO) << "Worker added to list: " << endpoint;
    } else {
        LOG(ERROR) << "Failed to append worker to file: " << m_workerListPath;
    }
}

void JobRuntime::RemoveWorkerFromFile(const std::string& endpoint) {
    std::lock_guard<std::mutex> lock(m_workerFileMutex);

    if (m_workerListPath.empty()) {
        LOG(ERROR) << "Worker list file not initialized";
        return;
    }

    auto endpoints = ReadWorkerEndpoints();

    auto it = std::remove(endpoints.begin(), endpoints.end(), endpoint);
    if (it == endpoints.end()) {
        LOG(WARNING) << "Worker not found for removal: " << endpoint;
        return;
    }

    endpoints.erase(it, endpoints.end());
    RewriteWorkerFile(endpoints);
    LOG(INFO) << "Worker removed from list: " << endpoint;
}

std::vector<std::string> JobRuntime::ReadWorkerEndpoints() {
    std::vector<std::string> endpoints;
    std::ifstream file(m_workerListPath);
    if (!file.is_open()) {
        return endpoints;
    }

    std::string line;
    while (std::getline(file, line)) {
        if (line.empty() || line[0] == '#') {
            continue;
        }
        endpoints.push_back(line);
    }
    file.close();

    return endpoints;
}

void JobRuntime::RewriteWorkerFile(const std::vector<std::string>& endpoints) {
    std::string tempPath = m_workerListPath + ".tmp";
    std::ofstream file(tempPath, std::ios::trunc);
    if (!file.is_open()) {
        LOG(ERROR) << "Failed to open worker list temp file: " << tempPath;
        return;
    }

    file << "# Worker list for brpc file:// naming service\n";
    file << "# Auto-generated by dcp JobRuntime\n";
    file << "# Format: ip:port (one per line)\n\n";

    for (const auto& endpoint : endpoints) {
        file << endpoint << "\n";
    }

    file.close();

    if (std::rename(tempPath.c_str(), m_workerListPath.c_str()) != 0) {
        LOG(ERROR) << "Failed to rename worker list file: " << tempPath << " -> " << m_workerListPath;
    }
}

std::vector<std::string> JobRuntime::GetOfflineWorkerEndpointsLocked() {
    std::shared_lock<std::shared_mutex> lock(m_workerRwMutex);
    std::vector<std::string> endpoints;
    uint64_t nowSec = m_nowSecProvider();
    for (const auto& [ep, w] : m_workerMap) {
        if (!w.online || (nowSec - w.lastHeartbeatSec >= m_heartbeatTimeoutSec)) {
            endpoints.push_back(w.endpoint);
        }
    }
    return endpoints;
}

bool JobRuntime::IsWorkerOnlineLocked(const std::string& endpoint) {
    auto iter = m_workerMap.find(endpoint);
    if (iter == m_workerMap.end()) return false;
    uint64_t nowSec = m_nowSecProvider();
    return iter->second.online && (nowSec - iter->second.lastHeartbeatSec < m_heartbeatTimeoutSec);
}

WorkerSnapshot JobRuntime::ToWorkerSnapshotLocked(const WorkerRecord& worker) const {
    WorkerSnapshot snapshot;
    snapshot.endpoint = worker.endpoint;
    snapshot.online = worker.online;
    snapshot.runningTaskCount = worker.runningTaskCount;
    snapshot.idleSlotCount = worker.idleSlotCount;
    snapshot.lastHeartbeatMs = worker.lastHeartbeatSec * 1000;
    return snapshot;
}

bool JobRuntime::EnsureDirectoryExists(const std::string& filePath) {
    size_t pos = filePath.find_last_of("/\\");
    if (pos == std::string::npos) {
        return true;
    }

    std::string dirPath = filePath.substr(0, pos);

    try {
        std::filesystem::create_directories(dirPath);
        return true;
    } catch (const std::exception& e) {
        LOG(ERROR) << "Failed to create directory " << dirPath << ": " << e.what();
        return false;
    }
}

}  // namespace dcp
