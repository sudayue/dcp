
#include "JobTable.h"

#include <chrono>
#include <stdexcept>
#include <utility>

#include "contracts/ExecutionState.h"

namespace dcp {
using dcp::execution_contract::ExecutionFailure;
using execution_contract::ExecutionCode;
using execution_contract::ExecutionOutcome;

JobTable::JobTable(JobTableOptions options)
    : m_options(std::move(options))
{
    const auto maxRetention = std::chrono::hours(24 * 365);
    if (m_options.resultRetention.count() <= 0 || m_options.resultRetention > maxRetention ||
        m_options.failureRetention.count() <= 0 || m_options.failureRetention > maxRetention ||
        m_options.tombstoneRetention.count() <= 0 || m_options.tombstoneRetention > maxRetention ||
        m_options.maxAdmittedJobs == 0 || m_options.maxErrorMessageSize == 0 || m_options.maxDiagnosticSize == 0 ||
        m_options.cleanupBatchSize == 0) {
        throw std::invalid_argument("Job 保留期限必须显式配置为正值，期限及元数据容量必须有界");
    }
}
bool JobTable::CreatePendingJob(
    const std::string& jobId, const execution_contract::ExecutionCall& invocation,
    const PayloadEncoding& expectedOutputEncoding, JobTimePoint deadline, JobTimePoint now, JobWallTimePoint wallNow
)
{
    if (jobId.empty() || m_jobs.count(jobId) != 0 || m_jobs.size() >= m_options.maxAdmittedJobs || deadline <= now) {
        return false;
    }
    JobRecord record;
    record.jobId = jobId;
    record.requestId = invocation.request.requestId;
    record.selection = dcp::PluginSelection{invocation.target, invocation.request.operation};
    record.expectedOutputEncoding = expectedOutputEncoding;
    record.deadline = deadline;
    record.maxResultSize = invocation.maxResultSize;
    record.resultRetention = m_options.resultRetention;
    record.createdAt = wallNow;
    record.updatedAt = wallNow;
    const auto inserted = m_deadlines.emplace(deadline, jobId);
    try {
        m_jobs.emplace(jobId, std::move(record));
    } catch (...) {
        m_deadlines.erase(inserted.first);
        throw;
    }
    return true;
}
bool JobTable::RemovePendingJob(const std::string& jobId)
{
    const auto found = m_jobs.find(jobId);
    if (found == m_jobs.end() || found->second.state != JobState::kPending) {
        return false;
    }
    m_deadlines.erase({found->second.deadline, jobId});
    m_jobs.erase(found);
    return true;
}
bool JobTable::MarkRunning(const std::string& jobId, JobTimePoint now, JobWallTimePoint wallNow)
{
    const auto found = m_jobs.find(jobId);
    if (found == m_jobs.end() || found->second.state != JobState::kPending || now >= found->second.deadline) {
        return false;
    }
    found->second.state = JobState::kRunning;
    found->second.progress.stage = "Running";
    found->second.updatedAt = wallNow;
    return true;
}
bool JobTable::UpdateProgress(
    const std::string& jobId, execution_contract::ExecutionProgress progress, JobWallTimePoint wallNow
)
{
    const auto found = m_jobs.find(jobId);
    if (found == m_jobs.end() ||
        (found->second.state != JobState::kPending && found->second.state != JobState::kRunning) ||
        !execution_contract::IsValidExecutionProgress(progress) || progress.stage == "Complete" ||
        progress.stage == "Publishing" ||
        !execution_contract::IsNewerProgressRevision(progress, found->second.progress)) {
        return false;
    }
    const auto& previous = found->second.progress;
    // revision 仅参与消息新旧判断；可见进度未变时不刷新 Job 的更新时间。
    const bool changed = progress.stage != previous.stage || progress.completed != previous.completed ||
                         progress.total != previous.total;
    found->second.progress = std::move(progress);
    if (!changed) {
        return true;
    }
    found->second.updatedAt = wallNow;
    return true;
}
std::optional<JobRecord> JobTable::BeginCompletion(const std::string& jobId, JobWallTimePoint wallNow)
{
    const auto found = m_jobs.find(jobId);
    if (found == m_jobs.end() ||
        (found->second.state != JobState::kPending && found->second.state != JobState::kRunning)) {
        return std::nullopt;
    }
    auto record = found->second;
    found->second.state = JobState::kPublishing;
    found->second.progress.stage = "Publishing";
    found->second.updatedAt = wallNow;
    return record;
}
void JobTable::CommitTerminal(
    JobRecord record, const TaskReport& outcome, std::optional<JobResultMetadata> result, JobFailureStage stage,
    JobTimePoint now, JobWallTimePoint wallNow
)
{
    auto expiry = now + m_options.failureRetention;
    if (result) {
        expiry = result->expiresAt;
    }
    record.state = JobState::kFailed;
    record.progress.stage = "Failed";
    if (outcome.IsSucceeded()) {
        record.state = JobState::kSucceeded;
        record.progress.stage = "Complete";
        if (record.progress.total == 0) {
            record.progress.total = 1;
        }
        record.progress.completed = record.progress.total;
    } else if (outcome.Code() == ExecutionCode::kTimeout) {
        record.state = JobState::kTimedOut;
        record.progress.stage = "TimedOut";
    } else if (outcome.Code() == ExecutionCode::kCancelled) {
        record.state = JobState::kCancelled;
        record.progress.stage = "Cancelled";
    }
    record.executionCode = outcome.Code();
    record.failureStage = stage;
    if (const auto* failure = std::get_if<ExecutionFailure>(&outcome.value)) {
        record.errorMessage = outcome.message.substr(0, m_options.maxErrorMessageSize);
        record.diagnostics = failure->diagnostics.substr(0, m_options.maxDiagnosticSize);
        record.externalCode = failure->externalCode;
    } else {
        record.errorMessage.clear();
        record.diagnostics.clear();
        record.externalCode = std::nullopt;
    }
    record.executionMayContinue = outcome.ExecutionMayContinue();
    record.updatedAt = wallNow;
    record.finishedAt = wallNow;
    record.result = std::move(result);
    m_terminal.emplace(expiry, record.jobId);
    m_deadlines.erase({record.deadline, record.jobId});
    m_jobs.at(record.jobId) = std::move(record);
}
bool JobTable::CompleteJob(
    const std::string& jobId, const ExecutionOutcome& outcome, std::optional<JobResultMetadata> result,
    JobFailureStage stage, JobTimePoint now, JobWallTimePoint wallNow
)
{
    TaskReport report;
    if (const auto* success = std::get_if<execution_contract::ExecutionSuccess>(&outcome.value)) {
        report = {
            TaskDelivered{success->resultEncoding, success->resultData.size(), success->receipt}, outcome.message
        };
    } else {
        report = {std::get<ExecutionFailure>(outcome.value), outcome.message};
    }
    return CompleteJob(jobId, report, std::move(result), stage, now, wallNow);
}
bool JobTable::CompleteJob(
    const std::string& jobId, const TaskReport& outcome, std::optional<JobResultMetadata> result, JobFailureStage stage,
    JobTimePoint now, JobWallTimePoint wallNow
)
{
    const auto found = m_jobs.find(jobId);
    if (found == m_jobs.end() || found->second.state != JobState::kPublishing ||
        outcome.IsSucceeded() != result.has_value() || (outcome.IsSucceeded() && now >= found->second.deadline)) {
        return false;
    }
    CommitTerminal(found->second, outcome, std::move(result), stage, now, wallNow);
    return true;
}
bool JobTable::FailPendingJob(const std::string& jobId, JobTimePoint now, JobWallTimePoint wallNow)
{
    const auto found = m_jobs.find(jobId);
    if (found == m_jobs.end() || found->second.state != JobState::kPending) {
        return false;
    }
    CommitTerminal(
        found->second, TaskReport::Failed(ExecutionCode::kUnavailable, "Master 停止，任务未派发"), std::nullopt,
        JobFailureStage::kShutdown, now, wallNow
    );
    return true;
}

bool JobTable::CancelJob(const std::string& jobId, JobTimePoint now, JobWallTimePoint wallNow, ExecutionCode reason)
{
    auto stage = JobFailureStage::kCancellation;
    std::string message;
    switch (reason) {
        case ExecutionCode::kCancelled:
            message = "Job 已取消";
            break;
        case ExecutionCode::kTimeout:
            message = "Job 执行期限已到";
            stage = JobFailureStage::kDeadline;
            break;
        case ExecutionCode::kStopping:
            message = "Job 服务正在停止";
            stage = JobFailureStage::kShutdown;
            break;
        default:
            return false;
    }
    const auto found = m_jobs.find(jobId);
    if (found == m_jobs.end() ||
        (found->second.state != JobState::kPending && found->second.state != JobState::kRunning &&
         found->second.state != JobState::kPublishing)) {
        return false;
    }
    CommitTerminal(
        found->second,
        TaskReport::Failed(reason, std::move(message), {}, std::nullopt, found->second.state != JobState::kPending),
        std::nullopt, stage, now, wallNow
    );
    return true;
}
std::optional<JobRecord> JobTable::FindJob(const std::string& jobId, JobTimePoint now) const
{
    const auto found = m_jobs.find(jobId);
    if (found == m_jobs.end()) {
        return std::nullopt;
    }
    auto record = found->second;
    if (record.result && now >= record.result->expiresAt) {
        record.resultExpired = true;
    }
    return record;
}
std::size_t JobTable::JobCount() const
{
    return m_jobs.size();
}
JobSweepChange JobTable::Sweep(JobTimePoint now, JobWallTimePoint wallNow)
{
    JobSweepChange change;
    change.releaseResults.reserve(m_options.cleanupBatchSize);
    std::size_t processed = 0;
    while (!m_deadlines.empty() && m_deadlines.begin()->first <= now && processed < m_options.cleanupBatchSize) {
        const auto jobId = m_deadlines.begin()->second;
        const auto& record = m_jobs.at(jobId);
        change.releaseResults.push_back(jobId);
        change.timedOutJobIds.push_back(jobId);
        CommitTerminal(
            record,
            TaskReport::Failed(
                ExecutionCode::kTimeout, "Job 已超过接纳时的执行期限", {}, std::nullopt,
                record.state == JobState::kRunning
            ),
            std::nullopt, JobFailureStage::kDeadline, now, wallNow
        );
        ++change.timedOutJobs;
        ++processed;
    }
    while (!m_terminal.empty() && m_terminal.begin()->first <= now && processed < m_options.cleanupBatchSize) {
        const auto key = *m_terminal.begin();
        auto found = m_jobs.find(key.second);
        auto& record = found->second;
        if (record.state == JobState::kSucceeded && !record.resultExpired) {
            change.releaseResults.push_back(key.second);
            record.resultExpired = true;
            const auto tombstoneExpiry = key.first + m_options.tombstoneRetention;
            if (tombstoneExpiry > now) {
                auto node = m_terminal.extract(m_terminal.begin());
                node.value().first = tombstoneExpiry;
                m_terminal.insert(std::move(node));
                ++processed;
                continue;
            }
        }
        m_jobs.erase(found);
        m_terminal.erase(m_terminal.begin());
        ++change.removedRecords;
        ++processed;
    }
    return change;
}
}  // namespace dcp
