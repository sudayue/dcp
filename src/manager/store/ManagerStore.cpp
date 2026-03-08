/**
 * @file ManagerStore.cpp
 * @brief Manager 作业/任务内存存储实现（纯存储，无分片/JSON 逻辑）
 */

#include "store/ManagerStore.h"

#include <butil/logging.h>

#include "error/ErrorCode.h"
#include "id/IdGenerator.h"

namespace dcp {

namespace {
constexpr std::size_t kJobIdLength = 16;
}

ManagerStore::ManagerStore(const std::function<uint64_t()>& nowMsProvider)
    : m_nowMsProvider(nowMsProvider) {}

void ManagerStore::CreateJob(
    const std::string& requestId,
    const std::vector<std::string>& shardPayloads,
    dcp::v1::SubmitJobResponse* response) {

    std::unique_lock<std::shared_mutex> lock(m_rwMutex);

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

void ManagerStore::QueryJob(
    const std::string& jobId,
    dcp::v1::QueryJobResponse* response) {

    std::shared_lock<std::shared_mutex> lock(m_rwMutex);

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

void ManagerStore::SetTaskRunning(const std::string& taskId) {
    std::unique_lock<std::shared_mutex> lock(m_rwMutex);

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
    task.leaseDeadlineMs = m_nowMsProvider() + m_leaseTimeoutMs;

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

void ManagerStore::ReportTaskResult(
    const dcp::v1::ReportResultRequest& request,
    dcp::v1::ReportResultResponse* response) {

    std::unique_lock<std::shared_mutex> lock(m_rwMutex);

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
            task.nextRetryTimeMs = m_nowMsProvider() + m_retryPolicy.NextRetryDelayMs(task.attempt);
            task.leasedWorkerId = "";
            task.leaseDeadlineMs = 0;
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

void ManagerStore::CancelJob(
    const std::string& jobId,
    dcp::v1::CancelJobResponse* response) {

    std::unique_lock<std::shared_mutex> lock(m_rwMutex);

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

void ManagerStore::RecoverExpiredTasks(uint64_t nowMs) {
    std::unique_lock<std::shared_mutex> lock(m_rwMutex);

    for (auto& [id, task] : m_taskMap) {
        if (task.status == TaskStatus::kCanceling &&
            task.leaseDeadlineMs > 0 && nowMs > task.leaseDeadlineMs) {
            task.status = TaskStatus::kCanceled;
            task.reportedAttempts.clear();
            RecalculateJobLocked(task.jobId);
            continue;
        }

        if (task.status == TaskStatus::kRunning &&
            task.leaseDeadlineMs > 0 && nowMs > task.leaseDeadlineMs) {
            if (m_retryPolicy.CanRetry(task.attempt) && task.attempt < task.maxRetry) {
                task.status = TaskStatus::kPending;
                task.attempt++;
                task.leasedWorkerId = "";
                task.leaseDeadlineMs = 0;
                m_pendingTaskQueue.push_back(task.taskId);
            } else {
                task.status = TaskStatus::kFailed;
                task.message = "lease expired and max retry reached";
            }
            RecalculateJobLocked(task.jobId);
        }
    }
}

void ManagerStore::SetLeaseTimeoutMs(uint64_t leaseTimeoutMs) {
    m_leaseTimeoutMs = leaseTimeoutMs;
}

void ManagerStore::SetRetryPolicy(const RetryPolicy& policy) {
    m_retryPolicy = policy;
}

void ManagerStore::RemovePendingTasksByJobIdLocked(const std::string& jobId) {
    std::deque<std::string> newQueue;
    for (const auto& tid : m_pendingTaskQueue) {
        auto it = m_taskMap.find(tid);
        if (it != m_taskMap.end() && it->second.jobId != jobId) {
            newQueue.push_back(tid);
        }
    }
    m_pendingTaskQueue = std::move(newQueue);
}

std::string ManagerStore::GenerateJobIdLocked() {
    for (;;) {
        const std::string jobId = GenerateRandomAlphaNumericId(kJobIdLength);
        if (m_jobMap.find(jobId) == m_jobMap.end()) return jobId;
    }
}

std::string ManagerStore::GenerateTaskIdLocked() {
    for (;;) {
        const std::string taskId = GenerateRandomAlphaNumericId(kJobIdLength);
        if (m_taskMap.find(taskId) == m_taskMap.end()) return taskId;
    }
}

void ManagerStore::RecalculateJobLocked(const std::string& jobId) {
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

}  // namespace dcp
