
#include "JobTable.h"

#include <algorithm>
#include <chrono>
#include <stdexcept>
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
std::optional<JobRecord> JobTable::BeginCompletion(const std::string& jobId, TaskReport evidence)
{
    const auto found = m_jobs.find(jobId);
    if (found == m_jobs.end() ||
        (found->second.State() != JobState::kPending && found->second.State() != JobState::kRunning)) {
        return std::nullopt;
    }
    // 报告的有限文本在进入表前收口；正文从不进入阶段记录。
    evidence.message.resize(std::min(evidence.message.size(), m_options.maxErrorMessageSize));
    if (auto* failure = std::get_if<ExecutionFailure>(&evidence.value)) {
        failure->diagnostics.resize(std::min(failure->diagnostics.size(), m_options.maxDiagnosticSize));
    }
    auto record = found->second;
    record.m_phase = JobRecord::Publishing{std::move(evidence)};
    // 返回副本先完成全部分配，之后以无抛移动提交阶段。
    auto claimed = record;
    found->second = std::move(record);
    return claimed;
}
void JobTable::CommitTerminal(
    JobRecord record, JobCompletion completion, JobTimePoint now, std::optional<JobResultExpiry> resultExpiry
)
{
    auto expiry = now + m_options.failureRetention;
    if (auto* result = std::get_if<TaskDelivered>(&completion)) {
        if (!resultExpiry.has_value()) {
            throw std::logic_error("成功 Job 缺少已持久提交的结果到期时间");
        }
        JobResultMetadata metadata{
            result->encoding, result->size, std::move(result->receipt), resultExpiry->observedExpiry,
            resultExpiry->expiresAtUtc
        };
        m_results.emplace(metadata.expiresAtUtc, record.jobId);
        record.m_phase = JobRecord::Succeeded{std::move(metadata)};
    } else {
        auto failure = std::get<JobFailure>(std::move(completion));
        failure.message.resize(std::min(failure.message.size(), m_options.maxErrorMessageSize));
        failure.execution.diagnostics.resize(std::min(failure.execution.diagnostics.size(), m_options.maxDiagnosticSize)
        );
        record.m_phase = std::move(failure);
    }
    if (!resultExpiry) {
        m_terminal.emplace(expiry, record.jobId);
    }
    m_deadlines.erase({record.deadline, record.jobId});
    m_jobs.at(record.jobId) = std::move(record);
}
bool JobTable::CompleteJob(
    const std::string& jobId, JobCompletion completion, JobTimePoint now, std::optional<JobResultExpiry> resultExpiry,
    std::string_view expectedToken
)
{
    const auto found = m_jobs.find(jobId);
    if (found == m_jobs.end() || (!expectedToken.empty() && found->second.resultToken != expectedToken)) {
        return false;
    }
    const auto* publishing = std::get_if<JobRecord::Publishing>(&found->second.m_phase);
    if (!publishing) {
        return false;
    }
    if (const auto* success = std::get_if<TaskDelivered>(&completion)) {
        const auto* evidence = std::get_if<TaskDelivered>(&publishing->evidence.value);
        if (!evidence || *evidence != *success || now >= found->second.deadline || !resultExpiry) {
            return false;
        }
    } else {
        // 存储、期限等后续失败只能改终结原因，不能抹去领取完成权时已经登记的执行事实。
        std::get<JobFailure>(completion).execution.fact = TerminationFact(found->second);
        resultExpiry.reset();
    }
    CommitTerminal(found->second, std::move(completion), now, resultExpiry);
    return true;
}
execution_contract::ExecutionFact JobTable::TerminationFact(const JobRecord& record)
{
    using execution_contract::ExecutionFact;
    if (std::holds_alternative<JobRecord::Pending>(record.m_phase)) {
        return ExecutionFact::kNotStarted;
    }
    if (std::holds_alternative<JobRecord::Running>(record.m_phase)) {
        return ExecutionFact::kMayContinue;
    }
    if (const auto* publishing = std::get_if<JobRecord::Publishing>(&record.m_phase)) {
        if (const auto* failure = std::get_if<ExecutionFailure>(&publishing->evidence.value)) {
            return failure->fact;
        }
        // 成功报告证明业务已返回；这里不据此释放实际执行或传输信用。
        return ExecutionFact::kUnspecified;
    }
    if (const auto* failure = record.Failure()) {
        return failure->execution.fact;
    }
    return ExecutionFact::kUnspecified;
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
                ExecutionCode::kUnavailable, {}, std::nullopt, execution_contract::ExecutionFact::kNotStarted
            ),
            "Master 停止，任务未派发", JobFailureStage::kShutdown
        },
        now
    );
    return true;
}

bool JobTable::CancelJob(const std::string& jobId, JobTimePoint now, ExecutionCode reason)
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
        (found->second.State() != JobState::kPending && found->second.State() != JobState::kRunning &&
         found->second.State() != JobState::kPublishing)) {
        return false;
    }
    JobFailure failure{
        ExecutionFailure::Create(reason, {}, std::nullopt, TerminationFact(found->second)), std::move(message), stage
    };
    CommitTerminal(found->second, std::move(failure), now);
    return true;
}
std::optional<JobRecord> JobTable::FindJob(const std::string& jobId, JobUtcTimePoint utcNow) const
{
    const auto found = m_jobs.find(jobId);
    if (found == m_jobs.end()) {
        return std::nullopt;
    }
    auto record = found->second;
    if (auto* success = std::get_if<JobRecord::Succeeded>(&record.m_phase);
        success && utcNow >= success->result.expiresAtUtc) {
        success->availability = JobRecord::ResultAvailability::kExpired;
    }
    return record;
}
std::size_t JobTable::JobCount() const
{
    return m_jobs.size();
}
JobSweepChange JobTable::Sweep(JobTimePoint now, JobUtcTimePoint utcNow)
{
    JobSweepChange change;
    change.releaseResults.reserve(m_options.cleanupBatchSize);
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
    while (!m_results.empty() && m_results.begin()->first <= utcNow && processed < m_options.cleanupBatchSize) {
        const auto key = *m_results.begin();
        auto& record = m_jobs.at(key.second);
        auto& success = std::get<JobRecord::Succeeded>(record.m_phase);
        change.releaseResults.push_back(key.second);
        change.releaseTokens.emplace_back(key.second, record.resultToken);
        success.availability = JobRecord::ResultAvailability::kExpired;
        const auto elapsed = std::chrono::duration_cast<JobTimePoint::duration>(utcNow - key.first);
        m_terminal.emplace(now - elapsed + m_options.tombstoneRetention, key.second);
        m_results.erase(m_results.begin());
        ++processed;
    }
    while (!m_terminal.empty() && m_terminal.begin()->first <= now && processed < m_options.cleanupBatchSize) {
        const auto key = *m_terminal.begin();
        auto found = m_jobs.find(key.second);
        m_jobs.erase(found);
        m_terminal.erase(m_terminal.begin());
        ++change.removedRecords;
        ++processed;
    }
    return change;
}
}  // namespace dcp
