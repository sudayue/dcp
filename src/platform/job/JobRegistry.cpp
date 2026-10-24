#include "JobRegistry.h"

#include <algorithm>
#include <chrono>
#include <exception>
#include <mutex>
#include <stdexcept>
#include <utility>

#include "infra/identity/Uuid.h"

namespace dcp {
namespace {
using execution_contract::ExecutionCode;

std::optional<std::string> ValidateSuccessfulResult(const JobRecord& record, const TaskDelivered& result)
{
    if (result.encoding != record.expectedOutputEncoding || result.size > record.maxResultSize) {
        return "成功结果合同或大小不符合接纳时的描述";
    }
    const auto& receipt = result.receipt;
    if (!IsValidUuid(receipt.pluginInstanceId)) {
        return "成功结果缺少实际执行回执";
    }
    const auto& selected = record.selection;
    if (receipt.target != selected.release || receipt.operation != selected.operation) {
        return "成功结果实际发布、操作或实例身份不匹配";
    }
    return std::nullopt;
}
}  // namespace

JobRegistry::JobRegistry(JobRegistryOptions options)
    : m_clockNow(options.clockNow ? std::move(options.clockNow) : [] { return JobTimePoint::clock::now(); })
    , m_memoryBudget(std::move(options.memoryBudget))
    , m_table(options)
{
    if (!m_memoryBudget) {
        throw std::invalid_argument("Job 必须装配进程统一内存预算");
    }
}
std::optional<storage::FileFailure> JobRegistry::CreatePendingJob(
    const std::string& jobId, const PreparedRootCall& prepared
)
{
    const auto token = GenerateUuidV4();
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    if (prepared.deadline <= m_clockNow()) {
        return storage::FileFailure{storage::FileCode::kInvalidArgument, "Job 接纳前执行期限已到"};
    }
    if (m_table.FindJob(jobId)) {
        return storage::FileFailure{storage::FileCode::kDuplicate, "Job 标识重复"};
    }
    auto inserted = m_results.emplace(jobId, ResultPhase::kAwaiting);
    try {
        if (m_table.CreatePendingJob(jobId, prepared, m_clockNow(), token)) {
            return std::nullopt;
        }
    } catch (...) {
        m_results.erase(inserted.first);
        throw;
    }
    m_results.erase(inserted.first);
    return storage::FileFailure{storage::FileCode::kCapacity, "Job 元数据容量已满或输入无效"};
}
bool JobRegistry::RemovePendingJob(const std::string& jobId)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    if (!m_table.RemovePendingJob(jobId)) {
        return false;
    }
    m_results.erase(jobId);
    m_changed.notify_all();
    return true;
}
bool JobRegistry::MarkRunning(const std::string& jobId, std::string_view expectedToken)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_table.MatchesJob(jobId, expectedToken) && m_table.MarkRunning(jobId, m_clockNow());
}
bool JobRegistry::CancelJob(const std::string& jobId, ExecutionCode reason, std::string_view expectedToken)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto record = m_table.FindJob(jobId);
    if (!record || (!expectedToken.empty() && record->resultToken != expectedToken) ||
        !m_table.CancelJob(jobId, m_clockNow(), reason)) {
        return false;
    }
    m_results.erase(jobId);
    m_changed.notify_all();
    return true;
}
std::variant<payload::PayloadReceiver, storage::FileFailure> JobRegistry::ReceiveResult(
    const std::string& jobId, PayloadEncoding encoding, std::size_t bytes, std::string_view expectedToken
)
{
    std::string token;
    std::size_t maxBytes = 0;
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        const auto record = m_table.FindJob(jobId);
        const auto found = m_results.find(jobId);
        if (!record || found == m_results.end() || record->State() != JobState::kRunning ||
            m_clockNow() >= record->deadline || (!expectedToken.empty() && record->resultToken != expectedToken)) {
            return storage::FileFailure{storage::FileCode::kNotReady, "根任务已结束或接收责任不属于本代"};
        }
        if (encoding != record->expectedOutputEncoding || bytes > record->maxResultSize) {
            return storage::FileFailure{storage::FileCode::kInvalidArgument, "根结果编码或真实长度不匹配"};
        }
        const auto* phase = std::get_if<ResultPhase>(&found->second);
        if (!phase || *phase != ResultPhase::kAwaiting) {
            return storage::FileFailure{storage::FileCode::kDuplicate, "根结果接收责任已经领取"};
        }
        found->second = ResultPhase::kReceiving;
        token = record->resultToken;
        maxBytes = record->maxResultSize;
    }
    auto received = payload::PayloadReceiver::BeginMemory(bytes, maxBytes, m_memoryBudget);
    // 分配在锁外；重新确认取消、超时及同名新接纳，不能将旧接收责任交给新一代。
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto current = m_table.FindJob(jobId);
    if (!current || current->resultToken != token || current->State() != JobState::kRunning ||
        m_clockNow() >= current->deadline || m_results.count(jobId) == 0) {
        return storage::FileFailure{storage::FileCode::kNotReady, "根结果接收期间任务已经结束"};
    }
    return received;
}
bool JobRegistry::CompleteTask(const std::string& jobId, TaskOutcome outcome, std::string_view expectedToken)
{
    TaskReport evidence;
    if (const auto* success = std::get_if<TaskSuccess>(&outcome.value)) {
        evidence = {
            TaskDelivered{success->resultEncoding, success->result.ByteSize(), success->receipt}, outcome.message
        };
    } else {
        evidence = {
            std::get<execution_contract::ExecutionFailure>(std::move(outcome.value)), std::move(outcome.message)
        };
    }
    std::optional<JobRecord> record;
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        auto current = m_table.FindJob(jobId);
        if (!current || (!expectedToken.empty() && current->resultToken != expectedToken) ||
            m_results.count(jobId) == 0) {
            return false;
        }
        if (const auto* success = std::get_if<TaskDelivered>(&evidence.value)) {
            if (auto error = ValidateSuccessfulResult(*current, *success)) {
                evidence = {
                    execution_contract::ExecutionFailure::Create(
                        ExecutionCode::kInternal, {}, std::nullopt, execution_contract::ExecutionFact::kMayContinue
                    ),
                    std::move(*error)
                };
            }
        }
        if (current->State() != JobState::kPending && current->State() != JobState::kRunning) {
            return false;
        }
        record = std::move(current);
    }
    if (!record) {
        return false;
    }
    JobCompletion completion;
    if (const auto* success = std::get_if<TaskDelivered>(&evidence.value)) {
        completion = *success;
        auto& body = std::get<TaskSuccess>(outcome.value).result;
        try {
            if (!body.IsMemory()) {
                completion = JobFailure{
                    execution_contract::ExecutionFailure::Create(ExecutionCode::kInternal),
                    "同步最终结果必须由内存接收器交付"
                };
            } else if (auto failure = body.MakeHot(m_memoryBudget)) {
                const auto code = failure->code == storage::FileCode::kCapacity ? ExecutionCode::kUnavailable
                                                                                : ExecutionCode::kInternal;
                completion =
                    JobFailure{execution_contract::ExecutionFailure::Create(code), std::move(failure->message)};
            }
        } catch (const std::exception& error) {
            completion =
                JobFailure{execution_contract::ExecutionFailure::Create(ExecutionCode::kInternal), error.what()};
        }
    } else {
        completion = JobFailure{
            std::get<execution_contract::ExecutionFailure>(std::move(evidence.value)), std::move(evidence.message)
        };
    }
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto now = m_clockNow();
    if (std::holds_alternative<TaskDelivered>(completion) && now >= record->deadline) {
        completion = JobFailure{
            execution_contract::ExecutionFailure::Create(ExecutionCode::kTimeout), "结果交付时 Job 执行期限已到"
        };
    }
    const auto found = m_results.find(jobId);
    if (found == m_results.end() || !m_table.CompleteJob(jobId, completion, now, record->resultToken)) {
        return false;
    }
    if (std::holds_alternative<TaskDelivered>(completion)) {
        // 槽位已在接纳时建立，正文无抛移动；锁内同时发布成功与唯一可领取结果。
        found->second = std::move(std::get<TaskSuccess>(outcome.value).result);
    } else {
        m_results.erase(found);
    }
    m_changed.notify_all();
    return true;
}
bool JobRegistry::FailPendingJob(const std::string& jobId, std::string_view expectedToken)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    if (!m_table.MatchesJob(jobId, expectedToken) || !m_table.FailPendingJob(jobId, m_clockNow())) {
        return false;
    }
    m_results.erase(jobId);
    m_changed.notify_all();
    return true;
}
std::optional<JobRecord> JobRegistry::FindJob(const std::string& jobId) const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_table.FindJob(jobId);
}
JobWaitResult JobRegistry::WaitForCompletion(
    const std::string& jobId, JobTimePoint deadline, const std::function<bool()>& stopRequested,
    std::string_view expectedToken
)
{
    for (;;) {
        // 中断回调可能查询或取消同一 Job，不能借用表锁调用外部代码。
        bool interrupted = false;
        try {
            interrupted = stopRequested && stopRequested();
        } catch (...) {
            interrupted = true;
        }
        std::unique_lock<bthread::Mutex> lock(m_mutex);
        auto record = m_table.FindJob(jobId);
        if (!record || (!expectedToken.empty() && record->resultToken != expectedToken)) {
            return JobWaitFailure{JobWaitCode::kNotFound, "等待的 Job 不存在或已清理"};
        }
        if (record->Result() || record->Failure()) {
            return std::move(*record);
        }
        if (interrupted) {
            return JobWaitFailure{JobWaitCode::kInterrupted, "等待 Job 完成已中断"};
        }
        const auto remaining =
            std::chrono::duration_cast<std::chrono::microseconds>(deadline - JobTimePoint::clock::now());
        if (remaining.count() <= 0) {
            return JobWaitFailure{JobWaitCode::kTimedOut, "等待 Job 完成的期限已到"};
        }
        m_changed.wait_for(lock, static_cast<long>(std::min(remaining, std::chrono::microseconds(100000)).count()));
    }
}
JobResultReadResult JobRegistry::AcquireResult(const std::string& jobId, std::string_view expectedToken)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto record = m_table.FindJob(jobId);
    if (!record || (!expectedToken.empty() && record->resultToken != expectedToken)) {
        return JobResultFailure{JobResultCode::kNotFound, "Job 不存在或已清理"};
    }
    if (const auto* failure = record->Failure()) {
        return JobResultFailure{JobResultCode::kFailed, failure->message};
    }
    const auto found = m_results.find(jobId);
    if (!record->Result() || found == m_results.end() || !std::holds_alternative<payload::Payload>(found->second)) {
        return JobResultFailure{JobResultCode::kNotReady, "Job 结果尚未完成或已移交"};
    }
    auto result = std::get<payload::Payload>(std::move(found->second));
    m_results.erase(found);
    return result;
}
void JobRegistry::ReleaseResult(const std::string& jobId, std::string_view expectedToken)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    if (m_table.MatchesJob(jobId, expectedToken)) {
        m_results.erase(jobId);
    }
}
JobResultSnapshot JobRegistry::ResultSnapshot() const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    JobResultSnapshot snapshot;
    for (const auto& [id, value] : m_results) {
        static_cast<void>(id);
        if (const auto* result = std::get_if<payload::Payload>(&value)) {
            snapshot.size += result->ByteSize();
            ++snapshot.entries;
        }
    }
    return snapshot;
}
std::size_t JobRegistry::JobCount() const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_table.JobCount();
}
JobSweepChange JobRegistry::CleanupTerminalJobs()
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    auto change = m_table.Sweep(m_clockNow());
    for (const auto& id : change.releaseResults) {
        m_results.erase(id);
    }
    if (change.timedOutJobs != 0 || change.removedRecords != 0) {
        m_changed.notify_all();
    }
    return change;
}
}  // namespace dcp
