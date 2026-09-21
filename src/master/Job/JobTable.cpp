/**
 * @file JobTable.cpp
 * @brief Master 异步 Job 状态与结果预算注册表实现
 */

#include "JobTable.h"

#include <algorithm>
#include <string_view>
#include <utility>

namespace dcp {
namespace {

using execution_contract::ExecutionCode;

constexpr const char* kResultStorageLimitMessage = "任务结果超过 Master 存储限制";

/// 错误文本被截断时追加的固定后缀，使调用方能识别文案不完整
constexpr std::string_view kErrorMessageTruncatedSuffix = "...[truncated]";

}  // namespace

JobTable::JobTable() : JobTable(JobTableOptions{}) {}

JobTable::JobTable(JobTableOptions options) : m_options(std::move(options)) {}

bool JobTable::CreatePendingJob(const std::string& jobId, const std::string& routeKey, JobTimePoint now)
{
    if (jobId.empty() || routeKey.empty()) {
        return false;
    }
    JobRecord record;
    record.jobId = jobId;
    record.routeKey = routeKey;
    record.updatedAt = now;
    return m_jobs.emplace(jobId, std::move(record)).second;
}

bool JobTable::RemovePendingJob(const std::string& jobId)
{
    const auto job = m_jobs.find(jobId);
    if (job == m_jobs.end() || job->second.state != JobState::kPending) {
        return false;
    }
    m_jobs.erase(job);
    return true;
}

bool JobTable::MarkRunning(const std::string& jobId, JobTimePoint now)
{
    const auto job = m_jobs.find(jobId);
    if (job == m_jobs.end() || job->second.state != JobState::kPending) {
        return false;
    }
    job->second.state = JobState::kRunning;
    job->second.updatedAt = now;
    return true;
}

bool JobTable::CompleteJob(const std::string& jobId, const execution_contract::ExecutionOutcome& outcome,
                           JobTimePoint now)
{
    const auto job = m_jobs.find(jobId);
    if (job == m_jobs.end() || IsTerminal(job->second.state)) {
        return false;
    }
    // 进入终态前强制数量硬上限，不依赖后台清扫的批量限速；
    // 本作业尚未终态，不在 m_terminalJobs 中，不会被自己触发的淘汰误删
    EnforceTerminalCapacity();
    JobRecord& record = job->second;
    if (!outcome.IsSucceeded()) {
        FailRecord(&record, outcome.Code(), outcome.Message().empty() ? "异步计算失败" : outcome.Message(), now);
        return true;
    }
    if (!StoreResult(&record, outcome.ResultJson())) {
        // 算法已成功但 Master 无法保留结果，属本机存储限制，不是算法或容量问题，
        // 因此归为 kInternal 而不是 kExecutionFailed / kUnavailable
        FailRecord(&record, ExecutionCode::kInternal, kResultStorageLimitMessage, now);
        return true;
    }
    record.state = JobState::kSucceeded;
    record.progressPercent = 100;
    record.executionCode = ExecutionCode::kSucceeded;
    ReleaseErrorBytes(&record);
    record.updatedAt = now;
    MarkTerminal(&record, now);
    return true;
}

bool JobTable::FailPendingJob(const std::string& jobId, const std::string& errorMessage, JobTimePoint now)
{
    const auto job = m_jobs.find(jobId);
    if (job == m_jobs.end() || job->second.state != JobState::kPending) {
        return false;
    }
    EnforceTerminalCapacity();
    // 派发失败（队列满或正在停止）：任务从未开始执行，归为 kUnavailable
    FailRecord(&job->second, ExecutionCode::kUnavailable, errorMessage, now);
    return true;
}

std::optional<JobRecord> JobTable::FindJob(const std::string& jobId) const
{
    const auto job = m_jobs.find(jobId);
    return job == m_jobs.end() ? std::nullopt : std::optional<JobRecord>(job->second);
}

std::size_t JobTable::JobCount() const
{
    return m_jobs.size();
}

std::size_t JobTable::CleanupTerminalJobs(JobTimePoint now)
{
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
        RemoveJob(oldest->second);
        ++removedCount;
    }
    return removedCount;
}

std::size_t JobTable::TotalResultBytes() const
{
    return m_totalResultBytes;
}

std::size_t JobTable::TotalErrorBytes() const
{
    return m_totalErrorBytes;
}

void JobTable::EnforceTerminalCapacity()
{
    while (!m_terminalJobs.empty() && m_terminalJobs.size() >= m_options.maxTerminalJobs) {
        const std::string oldestJobId = m_terminalJobs.begin()->second;
        const std::size_t sizeBeforeRemoval = m_terminalJobs.size();
        RemoveJob(oldestJobId);
        if (m_terminalJobs.size() >= sizeBeforeRemoval) {
            // 终态索引与主表不一致时 RemoveJob 不会缩小索引；退出而不是无限循环
            break;
        }
    }
}

bool JobTable::IsTerminal(JobState state)
{
    return state == JobState::kSucceeded || state == JobState::kFailed;
}

void JobTable::FailRecord(JobRecord* record, ExecutionCode code, const std::string& errorMessage, JobTimePoint now)
{
    record->state = JobState::kFailed;
    record->progressPercent = 100;
    record->executionCode = code;
    SetErrorMessage(record, errorMessage.empty() ? "任务执行失败" : errorMessage);
    record->updatedAt = now;
    MarkTerminal(record, now);
}

void JobTable::MarkTerminal(JobRecord* record, JobTimePoint now)
{
    if (!IsTerminal(record->state) || record->finishedAt.has_value()) {
        return;
    }
    record->finishedAt = now;
    m_terminalJobs.emplace(*record->finishedAt, record->jobId);
}

bool JobTable::StoreResult(JobRecord* record, const std::string& resultJson)
{
    const std::size_t newResultBytes = resultJson.size();
    const std::size_t oldResultBytes = record->resultJson.size();
    if (newResultBytes > m_options.maxResultBytesPerJob) {
        ClearResult(record);
        return false;
    }
    // 不可能装入时直接失败，**不淘汰任何旧数据**：淘汰既救不了本次提交（总额仍不够），
    // 又会白白丢弃已保留的成功结果。该分支仅在直接构造出单结果上限 > 总预算的
    // 不一致选项时可达（YAML 入口已拒绝这种组合）
    if (newResultBytes > m_options.maxTotalResultBytes) {
        return false;
    }
    const std::size_t additionalBytes = newResultBytes > oldResultBytes ? newResultBytes - oldResultBytes : 0;
    if (!ReclaimResultBudget(additionalBytes, record->jobId)) {
        ClearResult(record);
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

bool JobTable::ReclaimResultBudget(std::size_t requiredAdditionalBytes, const std::string& excludedJobId)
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
        RemoveJob(candidate->second);
    }
    return true;
}

void JobTable::ClearResult(JobRecord* record)
{
    m_totalResultBytes -= std::min(m_totalResultBytes, record->resultJson.size());
    record->resultJson.clear();
}

std::string JobTable::TruncateErrorMessage(const std::string& errorMessage) const
{
    if (errorMessage.size() <= m_options.maxErrorMessageBytes) {
        return errorMessage;
    }
    // 保留前缀 + 固定后缀，总长仍不超上限；上限小于后缀长时只留后缀
    const std::size_t suffixLength = kErrorMessageTruncatedSuffix.size();
    const std::size_t keptLength =
        m_options.maxErrorMessageBytes > suffixLength ? m_options.maxErrorMessageBytes - suffixLength : 0;
    return errorMessage.substr(0, keptLength) + std::string(kErrorMessageTruncatedSuffix);
}

void JobTable::SetErrorMessage(JobRecord* record, const std::string& errorMessage)
{
    ReleaseErrorBytes(record);
    record->errorMessage = TruncateErrorMessage(errorMessage);
    m_totalErrorBytes += record->errorMessage.size();
}

void JobTable::ReleaseErrorBytes(JobRecord* record)
{
    m_totalErrorBytes -= std::min(m_totalErrorBytes, record->errorMessage.size());
    record->errorMessage.clear();
}

void JobTable::RemoveJob(const std::string& jobId)
{
    const auto job = m_jobs.find(jobId);
    if (job == m_jobs.end()) {
        return;
    }
    if (job->second.finishedAt.has_value()) {
        m_terminalJobs.erase({*job->second.finishedAt, jobId});
    }
    ClearResult(&job->second);
    ReleaseErrorBytes(&job->second);
    m_jobs.erase(job);
}

}  // namespace dcp
