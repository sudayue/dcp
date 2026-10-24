
#include "JobRegistry.h"

#include <algorithm>
#include <chrono>
#include <exception>
#include <mutex>
#include <stdexcept>
#include <string_view>
#include <utility>

#include "infra/identity/Uuid.h"
#include "infra/log/Log.h"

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
JobFailure PublicationFailure(ExecutionCode code, std::string message, JobFailureStage stage)
{
    // 执行事实由表内已登记的完成证据决定；发布事务只提供新的终结原因。
    return {execution_contract::ExecutionFailure::Create(code), std::move(message), stage};
}
}  // namespace

JobRegistry::JobRegistry(JobRegistryOptions options, JobResultStore& store)
    : m_clockNow(options.clockNow ? std::move(options.clockNow) : [] { return JobTimePoint::clock::now(); })
    , m_maxAdmittedJobs(options.maxAdmittedJobs)
    , m_resultRetention(options.resultRetention)
    , m_table(options)
    , m_store(store)
{
    if (m_resultRetention.count() <= 0 || m_resultRetention > std::chrono::hours(24 * 365)) {
        throw std::invalid_argument("Job 结果保留期限必须显式配置为正值且不超过 365 天");
    }
}
std::optional<ResultStoreFailure> JobRegistry::CreatePendingJob(
    const std::string& jobId, const PreparedRootCall& prepared
)
{
    if (auto failure = m_store.Reserve(jobId, prepared.selected.maxResultSize)) {
        return failure;
    }
    std::optional<ResultStoreFailure> failure;
    const auto token = m_store.ReservationToken(jobId);
    const auto tokenView = token ? std::string_view(*token) : std::string_view{};
    try {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        const auto now = m_clockNow();
        if (prepared.deadline <= now) {
            failure = ResultStoreFailure{ResultStoreCode::kInvalidArgument, "Job 接纳前执行期限已到"};
        } else if (m_table.FindJob(jobId, m_store.UtcNow())) {
            failure = ResultStoreFailure{ResultStoreCode::kDuplicate, "Job 标识重复"};
        } else if (!token || !m_table.CreatePendingJob(jobId, prepared, now, *token)) {
            failure = ResultStoreFailure{ResultStoreCode::kCapacity, "Job 元数据容量已满，未到期结果保持可用"};
        }
    } catch (...) {
        m_store.Release(jobId, tokenView);
        throw;
    }
    if (failure) {
        m_store.Release(jobId, tokenView);
    }
    return failure;
}

bool JobRegistry::RemovePendingJob(const std::string& jobId)
{
    std::string token;
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        const auto record = m_table.FindJob(jobId, m_store.UtcNow());
        if (!record) {
            return false;
        }
        token = record->resultToken;
        if (!m_table.RemovePendingJob(jobId)) {
            return false;
        }
        m_changed.notify_all();
    }
    m_store.Release(jobId, token);
    return true;
}
bool JobRegistry::MarkRunning(const std::string& jobId)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto now = m_clockNow();
    return m_table.MarkRunning(jobId, now);
}

bool JobRegistry::CancelJob(const std::string& jobId, ExecutionCode reason)
{
    std::string token;
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        const auto record = m_table.FindJob(jobId, m_store.UtcNow());
        if (!record) {
            return false;
        }
        token = record->resultToken;
        if (!m_table.CancelJob(jobId, m_clockNow(), reason)) {
            return false;
        }
        m_changed.notify_all();
    }
    m_store.Release(jobId, token);
    return true;
}
std::variant<payload::PayloadReceiver, ResultStoreFailure> JobRegistry::ReceiveResult(
    const std::string& jobId, PayloadEncoding encoding, std::size_t bytes
)
{
    std::string token;
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        const auto record = m_table.FindJob(jobId, m_store.UtcNow());
        if (!record || record->State() != JobState::kRunning || m_clockNow() >= record->deadline) {
            return ResultStoreFailure{ResultStoreCode::kNotReady, "根任务已经结束或没有结果接收责任"};
        }
        token = record->resultToken;
        if (encoding != record->expectedOutputEncoding || bytes > record->maxResultSize) {
            return ResultStoreFailure{ResultStoreCode::kInvalidArgument, "根结果编码或真实长度不匹配"};
        }
    }
    // 取消可撤销预留；写入者在提交时再次核对同一物理对象，不能恢复已结束任务。
    return payload::PayloadReceiver::BeginReserved(bytes, m_store, jobId, token);
}

bool JobRegistry::CompleteTask(const std::string& jobId, TaskOutcome outcome)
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
        const auto current = m_table.FindJob(jobId, m_store.UtcNow());
        if (!current) {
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
        // 校验后的完成事实和 Publishing 在同一锁内登记；清扫不能看见丢失事实的中间阶段。
        record = m_table.BeginCompletion(jobId, evidence);
    }
    if (!record) {
        return false;
    }
    JobCompletion completion;
    if (const auto* success = std::get_if<TaskDelivered>(&evidence.value)) {
        completion = *success;
    } else {
        completion = JobFailure{
            std::get<execution_contract::ExecutionFailure>(std::move(evidence.value)), std::move(evidence.message),
            JobFailureStage::kExecution
        };
    }
    if (m_clockNow() >= record->deadline) {
        completion =
            PublicationFailure(ExecutionCode::kTimeout, "结果返回时 Job 执行期限已到", JobFailureStage::kDeadline);
    }
    std::optional<JobResultExpiry> resultExpiry;
    if (std::holds_alternative<TaskDelivered>(completion)) {
        try {
            const auto& body = std::get<TaskSuccess>(outcome.value).result;
            auto token = body.PublishedToken(m_store, jobId);
            if (token && *token != record->resultToken) {
                completion = PublicationFailure(
                    ExecutionCode::kInternal, "结果正文与接纳时的预留身份不符", JobFailureStage::kStorage
                );
            }
            if (!token && std::holds_alternative<TaskDelivered>(completion)) {
                auto published = [&] {
                    if (body.IsMemory()) {
                        return m_store.Publish(jobId, body.MemoryBytes(), record->resultToken);
                    }
                    return m_store.Publish(
                        jobId, body.ByteSize(),
                        [&body](
                            std::size_t offset, char* buffer, std::size_t length, std::size_t& received,
                            std::string& message
                        ) { return body.Read(offset, buffer, length, received, message); },
                        record->resultToken
                    );
                }();
                if (const auto* failure = std::get_if<ResultStoreFailure>(&published)) {
                    completion = PublicationFailure(
                        ExecutionCode::kInternal, "结果存储发布失败：" + failure->message, JobFailureStage::kStorage
                    );
                } else {
                    token = std::move(std::get<storage::FilePublication>(published).token);
                }
            }
            if (std::holds_alternative<TaskDelivered>(completion)) {
                if (!token) {
                    completion = PublicationFailure(
                        ExecutionCode::kInternal, "结果候选缺少精确发布身份", JobFailureStage::kStorage
                    );
                } else {
                    auto retained = m_store.Retain(jobId, *token, m_resultRetention);
                    if (const auto* failure = std::get_if<ResultStoreFailure>(&retained)) {
                        completion = PublicationFailure(
                            ExecutionCode::kInternal, "结果留存提交失败：" + failure->message, JobFailureStage::kStorage
                        );
                    } else {
                        const auto& retention = std::get<storage::FileRetention>(retained);
                        // 单调时间只投影给本次运行的观察值；权威期限直接来自持久提交。
                        resultExpiry = JobResultExpiry{
                            m_clockNow() + std::chrono::duration_cast<JobTimePoint::duration>(
                                               retention.expiresAtUtc - m_store.UtcNow()
                                           ),
                            retention.expiresAtUtc
                        };
                    }
                }
            }
        } catch (const std::exception& exception) {
            completion = PublicationFailure(
                ExecutionCode::kInternal, "结果存储发布异常：" + std::string(exception.what()),
                JobFailureStage::kStorage
            );
        } catch (...) {
            completion =
                PublicationFailure(ExecutionCode::kInternal, "结果存储发布发生未知异常", JobFailureStage::kStorage);
        }
    }
    bool committed = false;
    bool discard = false;
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        const auto now = m_clockNow();
        if (std::holds_alternative<TaskDelivered>(completion) && now >= record->deadline) {
            completion =
                PublicationFailure(ExecutionCode::kTimeout, "结果提交时 Job 执行期限已到", JobFailureStage::kDeadline);
        }
        const bool succeeded = std::holds_alternative<TaskDelivered>(completion);
        committed = m_table.CompleteJob(jobId, std::move(completion), now, resultExpiry, record->resultToken);
        discard = !committed || !succeeded;
        if (committed) {
            m_changed.notify_all();
        }
    }
    if (discard) {
        m_store.Release(jobId, record->resultToken);
    }
    return committed;
}

bool JobRegistry::FailPendingJob(const std::string& jobId)
{
    std::string token;
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        const auto record = m_table.FindJob(jobId, m_store.UtcNow());
        if (!record) {
            return false;
        }
        token = record->resultToken;
        if (!m_table.FailPendingJob(jobId, m_clockNow())) {
            return false;
        }
        m_changed.notify_all();
    }
    m_store.Release(jobId, token);
    return true;
}
std::optional<JobRecord> JobRegistry::FindJob(const std::string& jobId) const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_table.FindJob(jobId, m_store.UtcNow());
}
JobWaitResult JobRegistry::WaitForCompletion(
    const std::string& jobId, JobTimePoint deadline, const std::function<bool()>& stopRequested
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
        auto record = m_table.FindJob(jobId, m_store.UtcNow());
        if (!record) {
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
JobResultReadResult JobRegistry::AcquireResult(const std::string& jobId)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto record = m_table.FindJob(jobId, m_store.UtcNow());
    if (!record) {
        return JobResultFailure{JobResultCode::kNotFound, "Job 不存在或服务重启后无法识别"};
    }
    if (const auto* failure = record->Failure()) {
        return JobResultFailure{JobResultCode::kFailed, failure->message};
    }
    if (!record->Result()) {
        return JobResultFailure{JobResultCode::kNotReady, "Job 尚未产生可读结果"};
    }
    if (record->ResultExpired()) {
        return JobResultFailure{JobResultCode::kExpired, "成功结果已超过接纳时承诺的保留期限"};
    }
    auto result = m_store.Acquire(jobId);
    if (auto* lease = std::get_if<JobResultLease>(&result)) {
        return std::move(*lease);
    }
    auto& failure = std::get<ResultStoreFailure>(result);
    return JobResultFailure{
        failure.code == ResultStoreCode::kCapacity ? JobResultCode::kUnavailable : JobResultCode::kStorageError,
        std::move(failure.message)
    };
}
std::size_t JobRegistry::JobCount() const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_table.JobCount();
}
JobSweepChange JobRegistry::CleanupTerminalJobs()
{
    m_store.SweepExpired();
    JobSweepChange change;
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        change = m_table.Sweep(m_clockNow(), m_store.UtcNow());
        if (change.timedOutJobs != 0 || change.removedRecords != 0) {
            m_changed.notify_all();
        }
    }
    for (const auto& [jobId, token] : change.releaseTokens) {
        m_store.Release(jobId, token);
    }
    return change;
}
}  // namespace dcp
