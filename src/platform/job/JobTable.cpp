
#include "JobTable.h"

#include <algorithm>
#include <chrono>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace dcp {
using dcp::execution_contract::ExecutionFailure;
using execution_contract::ExecutionCode;

JobTable::JobTable(JobTableOptions options)
    : m_options(options)
{
    const auto maxRetention = std::chrono::hours(24 * 365);
    if (m_options.failureRetention.count() <= 0 || m_options.failureRetention > maxRetention ||
        m_options.tombstoneRetention.count() <= 0 || m_options.tombstoneRetention > maxRetention ||
        m_options.maxAdmittedJobs == 0 || m_options.maxErrorMessageSize == 0 || m_options.maxDiagnosticSize == 0 ||
        m_options.cleanupBatchSize == 0) {
        throw std::invalid_argument("Job 保留期限必须显式配置为正值，期限及元数据容量必须有界");
    }
}
bool JobTable::CreatePendingJob(
    const std::string& jobId, const PreparedRootCall& prepared, JobTimePoint now, std::string resultToken
)
{
    if (jobId.empty() || m_jobs.count(jobId) != 0 || m_jobs.size() >= m_options.maxAdmittedJobs ||
        prepared.deadline <= now) {
        return false;
    }
    JobRecord record;
    record.jobId = jobId;
    record.requestId = prepared.requestId;
    record.selection = prepared.selected.selection;
    record.expectedOutputEncoding = prepared.selected.operation.outputEncoding;
    record.deadline = prepared.deadline;
    record.maxResultSize = prepared.selected.maxResultSize;
    record.resultToken = std::move(resultToken);
    const auto inserted = m_deadlines.emplace(prepared.deadline, jobId);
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
    if (found == m_jobs.end() || found->second.State() != JobState::kPending) {
        return false;
    }
    m_deadlines.erase({found->second.deadline, jobId});
    m_jobs.erase(found);
    return true;
}
bool JobTable::MarkRunning(const std::string& jobId, JobTimePoint now)
{
    const auto found = m_jobs.find(jobId);
    if (found == m_jobs.end() || found->second.State() != JobState::kPending || now >= found->second.deadline) {
        return false;
    }
    found->second.m_phase = JobRecord::Running{};
    return true;
}
void JobTable::CommitTerminal(JobRecord record, JobCompletion completion, JobTimePoint now)
{
    auto expiry = now + m_options.failureRetention;
    if (auto* result = std::get_if<TaskDelivered>(&completion)) {
        JobResultMetadata metadata{result->encoding, result->size, std::move(result->receipt)};
        record.m_phase = JobRecord::Succeeded{std::move(metadata)};
        // 成功后仅保留有限观察元数据；正文的移交和释放不由此期限控制。
        expiry = now + m_options.tombstoneRetention;
    } else {
        auto failure = std::get<JobFailure>(std::move(completion));
        failure.message.resize(std::min(failure.message.size(), m_options.maxErrorMessageSize));
        failure.execution.diagnostics.resize(std::min(failure.execution.diagnostics.size(), m_options.maxDiagnosticSize)
        );
        record.m_phase = std::move(failure);
    }
    // 副本、索引查找键与终态索引全部准备完毕后，才无抛更新原记录和执行期限索引。
    const auto target = m_jobs.find(record.jobId);
    const auto deadline = m_deadlines.find({record.deadline, record.jobId});
    m_terminal.emplace(expiry, record.jobId);
    static_assert(std::is_nothrow_move_assignable_v<JobRecord>, "Job 终态必须支持无抛移动提交");
    target->second = std::move(record);
    m_deadlines.erase(deadline);
}
bool JobTable::CompleteJob(
    const std::string& jobId, JobCompletion completion, JobTimePoint now, std::string_view expectedToken
)
{
    const auto found = m_jobs.find(jobId);
    if (found == m_jobs.end() || (!expectedToken.empty() && found->second.resultToken != expectedToken) ||
        (found->second.State() != JobState::kPending && found->second.State() != JobState::kRunning)) {
        return false;
    }
    if (std::holds_alternative<TaskDelivered>(completion) && now >= found->second.deadline) {
        return false;
    }
    // 已校验的业务结论直接提交，失败回执的执行事实不按本地阶段重新解释。
    CommitTerminal(found->second, std::move(completion), now);
    return true;
}
execution_contract::ExecutionFact JobTable::TerminationFact(const JobRecord& record)
{
    if (record.State() == JobState::kPending) {
        return execution_contract::ExecutionFact::kNotStarted;
    }
    return execution_contract::ExecutionFact::kMayContinue;
}
bool JobTable::FailPendingJob(const std::string& jobId, JobTimePoint now)
{
    const auto found = m_jobs.find(jobId);
    if (found == m_jobs.end() || found->second.State() != JobState::kPending) {
        return false;
    }
    CommitTerminal(
        found->second,
        JobFailure{
            ExecutionFailure::Create(
                ExecutionCode::kStopping, {}, std::nullopt, execution_contract::ExecutionFact::kNotStarted
            ),
            "Master 停止，任务未派发"
        },
        now
    );
    return true;
}

bool JobTable::CancelJob(const std::string& jobId, JobTimePoint now, ExecutionCode reason)
{
    std::string message;
    switch (reason) {
        case ExecutionCode::kCancelled:
            message = "Job 已取消";
            break;
        case ExecutionCode::kTimeout:
            message = "Job 执行期限已到";
            break;
        case ExecutionCode::kStopping:
            message = "Job 服务正在停止";
            break;
        default:
            return false;
    }
    const auto found = m_jobs.find(jobId);
    if (found == m_jobs.end() ||
        (found->second.State() != JobState::kPending && found->second.State() != JobState::kRunning)) {
        return false;
    }
    JobFailure failure{
        ExecutionFailure::Create(reason, {}, std::nullopt, TerminationFact(found->second)), std::move(message)
    };
    CommitTerminal(found->second, std::move(failure), now);
    return true;
}
bool JobTable::MatchesJob(const std::string& jobId, std::string_view expectedToken) const noexcept
{
    const auto found = m_jobs.find(jobId);
    return found != m_jobs.end() && (expectedToken.empty() || found->second.resultToken == expectedToken);
}
std::optional<JobRecord> JobTable::FindJob(const std::string& jobId) const
{
    const auto found = m_jobs.find(jobId);
    if (found == m_jobs.end()) {
        return std::nullopt;
    }
    return found->second;
}
std::size_t JobTable::JobCount() const
{
    return m_jobs.size();
}
JobSweepChange JobTable::Sweep(JobTimePoint now)
{
    JobSweepChange change;
    change.releaseResults.reserve(m_options.cleanupBatchSize);
    change.releaseTokens.reserve(m_options.cleanupBatchSize);
    std::size_t processed = 0;
    while (!m_deadlines.empty() && m_deadlines.begin()->first <= now && processed < m_options.cleanupBatchSize) {
        const auto jobId = m_deadlines.begin()->second;
        change.releaseTokens.emplace_back(jobId, m_jobs.at(jobId).resultToken);
        change.releaseResults.push_back(jobId);
        change.timedOutJobIds.push_back(jobId);
        CancelJob(jobId, now, ExecutionCode::kTimeout);
        ++change.timedOutJobs;
        ++processed;
    }
    while (!m_terminal.empty() && m_terminal.begin()->first <= now && processed < m_options.cleanupBatchSize) {
        const auto terminal = m_terminal.begin();
        const auto& jobId = terminal->second;
        change.releaseResults.push_back(jobId);
        change.releaseTokens.emplace_back(jobId, m_jobs.at(jobId).resultToken);
        m_jobs.erase(jobId);
        m_terminal.erase(terminal);
        ++change.removedRecords;
        ++processed;
    }
    return change;
}
}  // namespace dcp
