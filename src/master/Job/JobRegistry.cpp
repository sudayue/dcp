/**
 * @file JobRegistry.cpp
 * @brief Master 异步 Job 状态与结果预算注册表实现
 */

#include "JobRegistry.h"

#include <algorithm>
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
    if (!succeeded) {
        FailRecord(&record, message.empty() ? "异步计算失败" : message);
        return true;
    }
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

std::optional<JobRecord> JobRegistry::FindJob(const std::string& jobId) const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto job = m_jobs.find(jobId);
    return job == m_jobs.end() ? std::nullopt : std::optional<JobRecord>(job->second);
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
        RemoveJobLocked(oldest->second);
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

void JobRegistry::FailRecord(JobRecord* record, const std::string& errorMessage)
{
    record->state = JobState::kFailed;
    record->progressPercent = 100;
    record->errorMessage = errorMessage.empty() ? "任务执行失败" : errorMessage;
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
    const std::size_t additionalBytes = newResultBytes > oldResultBytes ? newResultBytes - oldResultBytes : 0;
    if (!ReclaimResultBudgetLocked(additionalBytes, record->jobId)) {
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
        RemoveJobLocked(candidate->second);
    }
    return true;
}

void JobRegistry::ClearResultLocked(JobRecord* record)
{
    m_totalResultBytes -= std::min(m_totalResultBytes, record->resultJson.size());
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
