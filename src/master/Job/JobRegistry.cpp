/**
 * @file JobRegistry.cpp
 * @brief Master Job 投影与并发不变量实现
 */

#include "JobRegistry.h"

#include <algorithm>
#include <mutex>
#include <utility>

namespace dcp {

namespace {

constexpr const char* kResultStorageLimitMessage = "任务结果超过 Master 存储限制";

}  // namespace

JobRegistry::JobRegistry() : JobRegistry(JobRegistryOptions{}) {}

JobRegistry::JobRegistry(JobRegistryOptions options) : m_options(std::move(options))
{
    if (!m_options.clockNow) {
        m_options.clockNow = []() { return std::chrono::steady_clock::now(); };
    }
}

bool JobRegistry::CreatePendingJob(const JobRecord& record)
{
    if (record.jobId.empty() || record.routeKey.empty() || record.workerEndpoint.empty() ||
        record.workerInstanceId.empty() || record.state != dcp::v1::JOB_STATE_PENDING ||
        record.acceptedEventRevision != 0 || !record.result.fields().empty() || record.finishedAt.has_value()) {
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
    record.updatedAt = m_options.clockNow();
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto inserted = m_jobs.emplace(jobId, std::move(record));
    if (!inserted.second) {
        return false;
    }
    MarkTerminalLocked(&inserted.first->second);
    return true;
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

    if (!StoreResultLocked(&current, request.result())) {
        current.acceptedEventRevision = request.event_revision();
        FailRecord(&current, kResultStorageLimitMessage);
        return {dcp::v1::OPERATION_CODE_INVALID_ARGUMENT, current.errorMessage, current.acceptedEventRevision};
    }

    current.state = request.state();
    current.progressPercent = request.progress_percent();
    current.errorMessage = request.error_message();
    current.acceptedEventRevision = request.event_revision();
    current.updatedAt = m_options.clockNow();
    MarkTerminalLocked(&current);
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

    if (!StoreResultLocked(&current, refreshResult.result)) {
        FailRecord(&current, kResultStorageLimitMessage);
        return true;
    }

    current.state = refreshResult.state;
    current.progressPercent = refreshResult.progressPercent;
    current.errorMessage = refreshResult.errorMessage;
    current.updatedAt = m_options.clockNow();
    MarkTerminalLocked(&current);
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

std::size_t JobRegistry::CleanupTerminalJobs()
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto now = m_options.clockNow();
    std::size_t removedCount = 0;
    while (removedCount < m_options.cleanupBatchSize && !m_terminalJobs.empty()) {
        const auto oldest = m_terminalJobs.begin();
        const bool retentionExpired = m_options.terminalRetention != std::chrono::milliseconds::max() &&
                                      now - oldest->first > m_options.terminalRetention;
        const bool tooManyTerminalJobs = m_terminalJobs.size() > m_options.maxTerminalJobs;
        const bool overResultBudget = m_totalResultBytes > m_options.maxTotalResultBytes;
        if (!retentionExpired && !tooManyTerminalJobs && !overResultBudget) {
            break;
        }
        const std::string jobId = oldest->second;
        RemoveJobLocked(jobId);
        ++removedCount;
    }
    return removedCount;
}

std::size_t JobRegistry::TotalResultBytes() const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_totalResultBytes;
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
    record->updatedAt = m_options.clockNow();
    MarkTerminalLocked(record);
}

void JobRegistry::MarkTerminalLocked(JobRecord* record)
{
    if (!IsTerminal(record->state) || record->finishedAt.has_value()) {
        return;
    }
    record->finishedAt = m_options.clockNow();
    m_terminalJobs.emplace(*record->finishedAt, record->jobId);
}

bool JobRegistry::StoreResultLocked(JobRecord* record, const google::protobuf::Struct& result)
{
    const std::size_t newResultBytes = result.ByteSizeLong();
    const std::size_t oldResultBytes = record->result.ByteSizeLong();
    if (newResultBytes > m_options.maxResultBytesPerJob) {
        ClearResultLocked(record);
        return false;
    }

    const std::size_t requiredAdditionalBytes = newResultBytes > oldResultBytes ? newResultBytes - oldResultBytes : 0;
    if (!ReclaimResultBudgetLocked(requiredAdditionalBytes, record->jobId)) {
        ClearResultLocked(record);
        return false;
    }

    record->result.CopyFrom(result);
    if (newResultBytes >= oldResultBytes) {
        m_totalResultBytes += newResultBytes - oldResultBytes;
    } else {
        m_totalResultBytes -= oldResultBytes - newResultBytes;
    }
    return true;
}

bool JobRegistry::ReclaimResultBudgetLocked(std::size_t requiredAdditionalBytes, const std::string& excludedJobId)
{
    const auto hasBudget = [this, requiredAdditionalBytes]() {
        return requiredAdditionalBytes <= m_options.maxTotalResultBytes &&
               m_totalResultBytes <= m_options.maxTotalResultBytes - requiredAdditionalBytes;
    };
    while (!hasBudget()) {
        auto candidate = m_terminalJobs.begin();
        while (candidate != m_terminalJobs.end() && candidate->second == excludedJobId) {
            ++candidate;
        }
        if (candidate == m_terminalJobs.end()) {
            return false;
        }
        const std::string jobId = candidate->second;
        RemoveJobLocked(jobId);
    }
    return true;
}

void JobRegistry::ClearResultLocked(JobRecord* record)
{
    const std::size_t oldResultBytes = record->result.ByteSizeLong();
    m_totalResultBytes -= std::min(m_totalResultBytes, oldResultBytes);
    record->result.Clear();
}

void JobRegistry::RemoveJobLocked(const std::string& jobId)
{
    const auto job = m_jobs.find(jobId);
    if (job == m_jobs.end()) {
        return;
    }
    if (job->second.finishedAt.has_value()) {
        m_terminalJobs.erase({*job->second.finishedAt, jobId});
    }
    ClearResultLocked(&job->second);
    m_jobs.erase(job);
}

}  // namespace dcp
