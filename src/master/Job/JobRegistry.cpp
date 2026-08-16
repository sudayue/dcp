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
        record.workerInstanceId.empty() || record.state != JobState::kPending || record.acceptedEventRevision != 0 ||
        !record.resultJson.empty() || record.finishedAt.has_value()) {
        return false;
    }
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_jobs.emplace(record.jobId, record).second;
}

bool JobRegistry::CreatePendingJob(const std::string& jobId, const std::string& routeKey)
{
    if (jobId.empty() || routeKey.empty()) {
        return false;
    }
    JobRecord record;
    record.jobId = jobId;
    record.routeKey = routeKey;
    record.updatedAt = m_options.clockNow();
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_jobs.emplace(jobId, std::move(record)).second;
}

bool JobRegistry::RemovePendingJob(const std::string& jobId)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto job = m_jobs.find(jobId);
    if (job == m_jobs.end() || job->second.state != JobState::kPending) {
        return false;
    }
    m_jobs.erase(job);
    return true;
}

bool JobRegistry::MarkRunning(const std::string& jobId)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto job = m_jobs.find(jobId);
    if (job == m_jobs.end() || job->second.state != JobState::kPending) {
        return false;
    }
    job->second.state = JobState::kRunning;
    job->second.updatedAt = m_options.clockNow();
    return true;
}

bool JobRegistry::CompleteJob(const std::string& jobId, bool succeeded, const std::string& resultJson,
                              const std::string& message)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto job = m_jobs.find(jobId);
    if (job == m_jobs.end() || IsTerminal(job->second.state)) {
        return false;
    }

    JobRecord& record = job->second;
    if (succeeded) {
        if (!StoreResultLocked(&record, resultJson)) {
            FailRecord(&record, kResultStorageLimitMessage);
            return true;
        }
        record.state = JobState::kSucceeded;
        record.progressPercent = 100;
        record.errorMessage.clear();
        record.updatedAt = m_options.clockNow();
        MarkTerminalLocked(&record);
        return true;
    }

    FailRecord(&record, message.empty() ? "异步计算失败" : message);
    return true;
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
    record.state = JobState::kFailed;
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

JobEventApplyResult JobRegistry::ApplyWorkerEvent(const WorkerJobEvent& event, bool workerAvailable)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto job = m_jobs.find(event.jobId);
    if (job == m_jobs.end()) {
        return {JobEventCode::kNotFound, "Job 不存在", 0};
    }

    JobRecord& current = job->second;
    if (current.workerEndpoint != event.endpoint || current.workerInstanceId != event.workerInstanceId) {
        return {JobEventCode::kInvalidArgument, "事件 Worker 实例与 Job 绑定不一致", current.acceptedEventRevision};
    }
    if (event.revision <= current.acceptedEventRevision || IsTerminal(current.state)) {
        return {JobEventCode::kAlreadyExists, "事件已处理或 Job 已进入终态", current.acceptedEventRevision};
    }
    if (!workerAvailable) {
        FailRecord(&current, "事件来源 Worker 已失效或快照过期");
        return {JobEventCode::kUnavailable, current.errorMessage, current.acceptedEventRevision};
    }
    if (!IsValidTransition(current.state, event.state) || event.progressPercent > 100 ||
        event.progressPercent < current.progressPercent ||
        (event.state == JobState::kFailed && event.errorMessage.empty())) {
        return {JobEventCode::kInvalidArgument, "Job 状态事件无效", current.acceptedEventRevision};
    }

    if (!StoreResultLocked(&current, event.resultJson)) {
        current.acceptedEventRevision = event.revision;
        FailRecord(&current, kResultStorageLimitMessage);
        return {JobEventCode::kInvalidArgument, current.errorMessage, current.acceptedEventRevision};
    }

    current.state = event.state;
    current.progressPercent = event.progressPercent;
    current.errorMessage = event.errorMessage;
    current.acceptedEventRevision = event.revision;
    current.updatedAt = m_options.clockNow();
    MarkTerminalLocked(&current);
    return {JobEventCode::kOk, "事件已应用", current.acceptedEventRevision};
}

bool JobRegistry::ApplyWorkerRefresh(const std::string& jobId, const WorkerDispatchTarget& worker,
                                     const JobRefreshData& refreshData)
{
    if (!refreshData.fetched) {
        return false;
    }

    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto job = m_jobs.find(jobId);
    if (job == m_jobs.end()) {
        return false;
    }
    JobRecord& current = job->second;
    if (current.workerEndpoint != worker.endpoint || current.workerInstanceId != worker.workerInstanceId ||
        IsTerminal(current.state) || !IsValidTransition(current.state, refreshData.state) ||
        refreshData.progressPercent > 100 || refreshData.progressPercent < current.progressPercent) {
        return false;
    }

    if (!StoreResultLocked(&current, refreshData.resultJson)) {
        FailRecord(&current, kResultStorageLimitMessage);
        return true;
    }

    current.state = refreshData.state;
    current.progressPercent = refreshData.progressPercent;
    current.errorMessage = refreshData.errorMessage;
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

JobEventCode JobRegistry::ApplyDispatchAccepted(const std::string& jobId, const WorkerDispatchTarget& target)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto job = m_jobs.find(jobId);
    if (job == m_jobs.end()) {
        return JobEventCode::kNotFound;
    }
    JobRecord& record = job->second;
    if (record.workerEndpoint != target.endpoint || record.workerInstanceId != target.workerInstanceId) {
        return JobEventCode::kInvalidArgument;
    }
    if (IsTerminal(record.state)) {
        return JobEventCode::kAlreadyExists;
    }
    if (record.state == JobState::kRunning) {
        return JobEventCode::kOk;
    }
    record.state = JobState::kRunning;
    record.updatedAt = m_options.clockNow();
    return JobEventCode::kOk;
}

bool JobRegistry::ApplyDispatchFailureIfPending(const std::string& jobId, const std::string& errorMessage)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto job = m_jobs.find(jobId);
    if (job == m_jobs.end() || job->second.state != JobState::kPending) {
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

bool JobRegistry::IsTerminal(JobState state)
{
    return state == JobState::kSucceeded || state == JobState::kFailed;
}

bool JobRegistry::IsValidTransition(JobState currentState, JobState nextState)
{
    if (IsTerminal(currentState)) {
        return false;
    }
    if (currentState == JobState::kPending) {
        return nextState == JobState::kPending || nextState == JobState::kRunning || IsTerminal(nextState);
    }
    return currentState == JobState::kRunning && (nextState == JobState::kRunning || IsTerminal(nextState));
}

void JobRegistry::FailRecord(JobRecord* record, const std::string& errorMessage)
{
    record->state = JobState::kFailed;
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

bool JobRegistry::StoreResultLocked(JobRecord* record, const std::string& resultJson)
{
    const std::size_t newResultBytes = resultJson.size();
    const std::size_t oldResultBytes = record->resultJson.size();
    if (newResultBytes > m_options.maxResultBytesPerJob) {
        ClearResultLocked(record);
        return false;
    }

    const std::size_t requiredAdditionalBytes = newResultBytes > oldResultBytes ? newResultBytes - oldResultBytes : 0;
    if (!ReclaimResultBudgetLocked(requiredAdditionalBytes, record->jobId)) {
        ClearResultLocked(record);
        return false;
    }

    record->resultJson = resultJson;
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
    const std::size_t oldResultBytes = record->resultJson.size();
    m_totalResultBytes -= std::min(m_totalResultBytes, oldResultBytes);
    record->resultJson.clear();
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
