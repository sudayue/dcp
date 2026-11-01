#include "JobRegistry.h"

#include <algorithm>
#include <chrono>
#include <exception>
#include <mutex>
#include <stdexcept>
#include <utility>
#include <vector>

#include <bthread/bthread.h>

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
    , m_table(options)
    , m_resultResources(std::move(options.resultFiles), options.maxHotResults, options.maxHotResultBytes)
{
}
std::optional<JobAdmissionFailure> JobRegistry::CreatePendingJob(
    const std::string& jobId, const PreparedRootCall& prepared
)
{
    const auto token = GenerateUuidV4();
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    if (prepared.deadline <= m_clockNow()) {
        return JobAdmissionFailure{JobAdmissionCode::kInvalidArgument, "Job 接纳前执行期限已到"};
    }
    if (m_table.MatchesJob(jobId, {})) {
        return JobAdmissionFailure{JobAdmissionCode::kDuplicate, "Job 标识重复"};
    }
    auto inserted =
        m_results.emplace(jobId, ResultEntry{m_resultResources.CreateReservation(), ResultPhase::kAwaiting});
    try {
        if (m_table.CreatePendingJob(jobId, prepared, m_clockNow(), token)) {
            return std::nullopt;
        }
    } catch (...) {
        m_results.erase(inserted.first);
        throw;
    }
    m_results.erase(inserted.first);
    return JobAdmissionFailure{JobAdmissionCode::kCapacity, "Job 元数据容量已满或输入无效"};
}
bool JobRegistry::RemovePendingJob(const std::string& jobId)
{
    std::optional<ResultEntry> retired;
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        if (!m_table.RemovePendingJob(jobId)) {
            return false;
        }
        if (const auto found = m_results.find(jobId); found != m_results.end()) {
            retired.emplace(std::move(found->second));
            m_results.erase(found);
        }
        m_changed.notify_all();
    }
    if (retired) {
        retired->reservation->Cancel(ExecutionCode::kCancelled);
    }
    return true;
}
bool JobRegistry::MarkRunning(const std::string& jobId, std::string_view expectedToken)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_table.MatchesJob(jobId, expectedToken) && m_table.MarkRunning(jobId, m_clockNow());
}
bool JobRegistry::CancelJob(const std::string& jobId, ExecutionCode reason, std::string_view expectedToken)
{
    std::optional<ResultEntry> retired;
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        if (!m_table.MatchesJob(jobId, expectedToken) || !m_table.CancelJob(jobId, m_clockNow(), reason)) {
            return false;
        }
        if (const auto found = m_results.find(jobId); found != m_results.end()) {
            retired.emplace(std::move(found->second));
            m_results.erase(found);
        }
        m_changed.notify_all();
    }
    if (retired) {
        retired->reservation->Cancel(reason);
    }
    return true;
}
JobResultReceive JobRegistry::ReceiveResult(
    const std::string& jobId, PayloadEncoding encoding, std::size_t bytes, std::string_view expectedToken
)
{
    std::string token;
    std::size_t maxBytes = 0;
    std::shared_ptr<JobResultReservation> reservation;
    JobTimePoint deadline;
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        const auto record = m_table.FindJob(jobId);
        const auto found = m_results.find(jobId);
        if (!record || found == m_results.end() || record->State() != JobState::kRunning ||
            (!expectedToken.empty() && record->resultToken != expectedToken)) {
            return JobResultReceiveFailure{ExecutionCode::kCancelled, "根任务已结束或接收责任不属于本代"};
        }
        const auto remaining = record->deadline - m_clockNow();
        if (remaining <= JobTimePoint::duration::zero()) {
            return JobResultReceiveFailure{ExecutionCode::kTimeout, "根结果接收前调用期限已到"};
        }
        if (encoding != record->expectedOutputEncoding || bytes > record->maxResultSize) {
            return JobResultReceiveFailure{ExecutionCode::kInternal, "根结果编码或真实长度不匹配"};
        }
        const auto* phase = std::get_if<ResultPhase>(&found->second.value);
        if (!phase || *phase != ResultPhase::kAwaiting) {
            return JobResultReceiveFailure{ExecutionCode::kInternal, "根结果接收责任已经领取"};
        }
        found->second.value = ResultPhase::kReceiving;
        reservation = found->second.reservation;
        token = record->resultToken;
        maxBytes = record->maxResultSize;
        deadline = JobTimePoint::clock::now() + remaining;
    }
    // 工厂和存储等待均在 Registry 锁外；取消可直接通知资源状态，不依赖同一流的 on_closed。
    auto received = reservation->Receive(bytes, maxBytes, deadline);
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto current = m_table.FindJob(jobId);
    if (!current || current->resultToken != token || current->State() != JobState::kRunning ||
        !m_results.contains(jobId)) {
        return JobResultReceiveFailure{ExecutionCode::kCancelled, "根结果接收期间任务已经结束"};
    }
    if (m_clockNow() >= current->deadline) {
        return JobResultReceiveFailure{ExecutionCode::kTimeout, "根结果接收期间调用期限已到"};
    }
    return received;
}
std::shared_ptr<JobResultReservation> JobRegistry::ResultReservation(const std::string& jobId, std::string_view token)
    const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto found = m_results.find(jobId);
    if (!m_table.MatchesJob(jobId, token) || found == m_results.end()) {
        return {};
    }
    return found->second.reservation;
}
void JobRegistry::OpenResults()
{
    m_resultResources.Open();
}
void JobRegistry::CloseResults()
{
    m_resultResources.Close();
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
            !m_results.contains(jobId)) {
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
        if (const auto* success = std::get_if<TaskDelivered>(&evidence.value);
            success && !m_results.at(jobId).reservation->Received(success->size)) {
            evidence = {
                execution_contract::ExecutionFailure::Create(ExecutionCode::kInternal), "成功结果未由本代接收责任交付"
            };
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
        found->second.value = std::move(std::get<TaskSuccess>(outcome.value).result);
    } else {
        found->second.reservation->Cancel(std::get<JobFailure>(completion).execution.code);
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
    if (const auto found = m_results.find(jobId); found != m_results.end()) {
        found->second.reservation->Cancel(ExecutionCode::kCancelled);
        m_results.erase(found);
    }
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
    if (!record->Result() || found == m_results.end() ||
        !std::holds_alternative<payload::Payload>(found->second.value)) {
        return JobResultFailure{JobResultCode::kNotReady, "Job 结果尚未完成或已移交"};
    }
    JobResult result(found->second.reservation, std::get<payload::Payload>(std::move(found->second.value)));
    m_results.erase(found);
    return result;
}
void JobRegistry::ReleaseResult(const std::string& jobId, std::string_view expectedToken)
{
    std::optional<ResultEntry> retired;
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        if (m_table.MatchesJob(jobId, expectedToken)) {
            if (const auto found = m_results.find(jobId); found != m_results.end()) {
                retired.emplace(std::move(found->second));
                m_results.erase(found);
            }
        }
    }
    // 冷结果的最后租约会删除文件，必须在 Registry 锁外销毁。
    if (retired) {
        retired->reservation->Cancel(ExecutionCode::kCancelled);
    }
}
JobResultSnapshot JobRegistry::ResultSnapshot() const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    JobResultSnapshot snapshot;
    for (const auto& [id, value] : m_results) {
        static_cast<void>(id);
        if (const auto* result = std::get_if<payload::Payload>(&value.value)) {
            snapshot.size += result->ByteSize();
            ++snapshot.entries;
        }
    }
    snapshot.resources = m_resultResources.Snapshot();
    return snapshot;
}
std::size_t JobRegistry::JobCount() const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_table.JobCount();
}
JobSweepChange JobRegistry::CleanupTerminalJobs()
{
    std::vector<ResultEntry> retired;
    JobSweepChange change;
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        // 先准备退休容量，分配失败不改变表状态；移动不会复制正文或执行文件 IO。
        retired.reserve(m_results.size());
        change = m_table.Sweep(m_clockNow());
        for (const auto& id : change.releaseResults) {
            if (const auto found = m_results.find(id); found != m_results.end()) {
                retired.push_back(std::move(found->second));
                m_results.erase(found);
            }
        }
        if (change.timedOutJobs != 0 || change.removedRecords != 0) {
            m_changed.notify_all();
        }
    }
    for (const auto& result : retired) {
        result.reservation->Cancel(ExecutionCode::kTimeout);
    }
    return change;
}
}  // namespace dcp
