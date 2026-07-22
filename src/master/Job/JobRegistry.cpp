/**
 * @file JobRegistry.cpp
 * @brief Master Job 投影与并发不变量实现
 */

#include "JobRegistry.h"

#include <mutex>
#include <utility>

namespace dcp {

bool JobRegistry::CreatePendingJob(const JobRecord& record)
{
    if (record.jobId.empty() || record.routeKey.empty() || record.workerEndpoint.empty() ||
        record.workerInstanceId.empty() || record.state != dcp::v1::JOB_STATE_PENDING ||
        record.acceptedEventRevision != 0) {
        return false;
    }
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_jobs.emplace(record.jobId, record).second;
}

bool JobRegistry::CreateFailedJob(const std::string& jobId, const std::string& routeKey,
                                  const std::string& errorMessage)
{
    if (jobId.empty() || routeKey.empty() || errorMessage.empty()) {
        return false;
    }

    JobRecord record;
    record.jobId = jobId;
    record.routeKey = routeKey;
    record.state = dcp::v1::JOB_STATE_FAILED;
    record.progressPercent = 100;
    record.errorMessage = errorMessage;
    record.updatedAt = std::chrono::steady_clock::now();
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_jobs.emplace(jobId, std::move(record)).second;
}

std::optional<JobRecord> JobRegistry::FindJob(const std::string& jobId) const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto job = m_jobs.find(jobId);
    return job == m_jobs.end() ? std::nullopt : std::optional<JobRecord>(job->second);
}

JobEventApplyResult JobRegistry::ApplyWorkerEvent(const dcp::v1::ReportJobEventRequest& request, bool workerAvailable)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto job = m_jobs.find(request.job_id());
    if (job == m_jobs.end()) {
        return {dcp::v1::OPERATION_CODE_NOT_FOUND, "Job 不存在", 0};
    }

    JobRecord& current = job->second;
    if (current.workerEndpoint != request.endpoint() || current.workerInstanceId != request.worker_instance_id()) {
        return {dcp::v1::OPERATION_CODE_INVALID_ARGUMENT, "事件 Worker 实例与 Job 绑定不一致",
                current.acceptedEventRevision};
    }
    if (request.event_revision() <= current.acceptedEventRevision || IsTerminal(current.state)) {
        return {dcp::v1::OPERATION_CODE_ALREADY_EXISTS, "事件已处理或 Job 已进入终态", current.acceptedEventRevision};
    }
    if (!workerAvailable) {
        FailRecord(&current, "事件来源 Worker 已失效或快照过期");
        return {dcp::v1::OPERATION_CODE_UNAVAILABLE, current.errorMessage, current.acceptedEventRevision};
    }
    if (!IsValidTransition(current.state, request.state()) || request.progress_percent() > 100 ||
        request.progress_percent() < current.progressPercent ||
        (request.state() == dcp::v1::JOB_STATE_FAILED && request.error_message().empty())) {
        return {dcp::v1::OPERATION_CODE_INVALID_ARGUMENT, "Job 状态事件无效", current.acceptedEventRevision};
    }

    current.state = request.state();
    current.progressPercent = request.progress_percent();
    current.result.CopyFrom(request.result());
    current.errorMessage = request.error_message();
    current.acceptedEventRevision = request.event_revision();
    current.updatedAt = std::chrono::steady_clock::now();
    return {dcp::v1::OPERATION_CODE_OK, "事件已应用", current.acceptedEventRevision};
}

bool JobRegistry::ApplyWorkerRefresh(const std::string& jobId, const WorkerDispatchTarget& worker,
                                     const RefreshTaskResult& refreshResult)
{
    if (!refreshResult.fetched) {
        return false;
    }

    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto job = m_jobs.find(jobId);
    if (job == m_jobs.end()) {
        return false;
    }
    JobRecord& current = job->second;
    if (current.workerEndpoint != worker.endpoint || current.workerInstanceId != worker.workerInstanceId ||
        IsTerminal(current.state) || !IsValidTransition(current.state, refreshResult.state) ||
        refreshResult.progressPercent > 100 || refreshResult.progressPercent < current.progressPercent) {
        return false;
    }

    current.state = refreshResult.state;
    current.progressPercent = refreshResult.progressPercent;
    current.result.CopyFrom(refreshResult.result);
    current.errorMessage = refreshResult.errorMessage;
    current.updatedAt = std::chrono::steady_clock::now();
    return true;
}

bool JobRegistry::ApplyDispatchFailure(const std::string& jobId, const std::string& errorMessage)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto job = m_jobs.find(jobId);
    if (job == m_jobs.end() || IsTerminal(job->second.state)) {
        return false;
    }
    FailRecord(&job->second, errorMessage);
    return true;
}

std::size_t JobRegistry::FailJobsForWorker(const std::string& endpoint, const std::string& workerInstanceId,
                                           const std::string& errorMessage)
{
    return FailJobsForWorkers(WorkerSessionSet{{endpoint, workerInstanceId}}, errorMessage);
}

WorkerSessionSet JobRegistry::ListActiveWorkerSessions() const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    WorkerSessionSet sessions;
    for (const auto& job : m_jobs) {
        if (!IsTerminal(job.second.state) && !job.second.workerEndpoint.empty()) {
            sessions.insert({job.second.workerEndpoint, job.second.workerInstanceId});
        }
    }
    return sessions;
}

std::size_t JobRegistry::FailJobsForWorkers(const WorkerSessionSet& unavailableWorkers, const std::string& errorMessage)
{
    if (unavailableWorkers.empty()) {
        return 0;
    }

    std::lock_guard<bthread::Mutex> lock(m_mutex);
    std::size_t failedCount = 0;
    for (auto& job : m_jobs) {
        JobRecord& record = job.second;
        if (IsTerminal(record.state) ||
            unavailableWorkers.find({record.workerEndpoint, record.workerInstanceId}) == unavailableWorkers.end()) {
            continue;
        }
        FailRecord(&record, errorMessage);
        ++failedCount;
    }
    return failedCount;
}

std::vector<JobRecord> JobRegistry::ListActiveJobs() const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    std::vector<JobRecord> result;
    for (const auto& job : m_jobs) {
        if (!IsTerminal(job.second.state)) {
            result.push_back(job.second);
        }
    }
    return result;
}

std::size_t JobRegistry::JobCount() const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_jobs.size();
}

bool JobRegistry::IsTerminal(dcp::v1::JobState state)
{
    return state == dcp::v1::JOB_STATE_SUCCEEDED || state == dcp::v1::JOB_STATE_FAILED;
}

bool JobRegistry::IsValidTransition(dcp::v1::JobState currentState, dcp::v1::JobState nextState)
{
    if (nextState == dcp::v1::JOB_STATE_UNSPECIFIED || IsTerminal(currentState)) {
        return false;
    }
    if (currentState == dcp::v1::JOB_STATE_PENDING) {
        return nextState == dcp::v1::JOB_STATE_PENDING || nextState == dcp::v1::JOB_STATE_RUNNING ||
               IsTerminal(nextState);
    }
    return currentState == dcp::v1::JOB_STATE_RUNNING &&
           (nextState == dcp::v1::JOB_STATE_RUNNING || IsTerminal(nextState));
}

void JobRegistry::FailRecord(JobRecord* record, const std::string& errorMessage)
{
    record->state = dcp::v1::JOB_STATE_FAILED;
    record->progressPercent = 100;
    record->errorMessage = errorMessage.empty() ? "任务分发失败" : errorMessage;
    record->updatedAt = std::chrono::steady_clock::now();
}

}  // namespace dcp
