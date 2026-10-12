
#include "JobRegistry.h"

#include <chrono>
#include <mutex>
#include <utility>

#include "infra/identity/Uuid.h"
#include "infra/log/Log.h"

namespace dcp {
using dcp::execution_contract::ExecutionSuccess;
namespace {
using execution_contract::ExecutionCode;
using execution_contract::ExecutionOutcome;

std::optional<std::string> ValidateSuccessfulResult(const JobRecord& record, const JobResultMetadata& result)
{
    if (result.encoding != record.expectedOutputEncoding || result.bytes > record.maxResultBytes) {
        return "成功结果合同或大小不符合接纳时的描述";
    }
    const auto& receipt = result.receipt;
    if (!IsValidUuid(receipt.pluginInstanceId)) {
        return "成功结果缺少实际执行回执";
    }
    const auto& selected = record.selection;
    if (receipt.target.pluginId != selected.release.pluginId || receipt.target.version != selected.release.version ||
        receipt.target.packageDigest != selected.release.packageDigest || receipt.operation != selected.operation ||
        !IsValidUuid(receipt.pluginInstanceId)) {
        return "成功结果实际发布、操作或实例身份不匹配";
    }
    return std::nullopt;
}
}  // namespace

JobRegistry::JobRegistry(JobRegistryOptions options, JobResultStore& store)
    : m_clockNow(options.clockNow ? std::move(options.clockNow) : [] { return JobTimePoint::clock::now(); })
    , m_wallClockNow(
          options.wallClockNow ? std::move(options.wallClockNow) : [] { return JobWallTimePoint::clock::now(); }
      )
    , m_resultRetention(options.resultRetention)
    , m_table(options)
    , m_store(store)
{
}
std::optional<ResultStoreFailure> JobRegistry::CreatePendingJob(
    const std::string& jobId, const execution_contract::ExecutionCall& invocation,
    const PayloadEncoding& expectedOutputEncoding, JobTimePoint deadline
)
{
    if (auto failure = m_store.Reserve(jobId, invocation.maxResultBytes)) {
        return failure;
    }
    std::optional<ResultStoreFailure> failure;
    try {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        const auto now = m_clockNow();
        const auto wallNow = m_wallClockNow();
        if (deadline <= now) {
            failure = ResultStoreFailure{ResultStoreCode::kInvalidArgument, "Job 接纳前执行期限已到"};
        } else if (m_table.FindJob(jobId, now)) {
            failure = ResultStoreFailure{ResultStoreCode::kDuplicate, "Job 标识重复"};
        } else if (!m_table.CreatePendingJob(jobId, invocation, expectedOutputEncoding, deadline, now, wallNow)) {
            failure = ResultStoreFailure{ResultStoreCode::kCapacity, "Job 元数据容量已满，未到期结果保持可用"};
        }
    } catch (...) {
        m_store.Release(jobId);
        throw;
    }
    if (failure) {
        m_store.Release(jobId);
    }
    return failure;
}

bool JobRegistry::RemovePendingJob(const std::string& jobId)
{
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        if (!m_table.RemovePendingJob(jobId)) {
            return false;
        }
    }
    m_store.Release(jobId);
    return true;
}
bool JobRegistry::MarkRunning(const std::string& jobId)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto now = m_clockNow();
    const auto wallNow = m_wallClockNow();
    return m_table.MarkRunning(jobId, now, wallNow);
}

bool JobRegistry::CancelJob(const std::string& jobId)
{
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        if (!m_table.CancelJob(jobId, m_clockNow(), m_wallClockNow())) {
            return false;
        }
    }
    m_store.Release(jobId);
    return true;
}
bool JobRegistry::CompleteJob(const std::string& jobId, ExecutionOutcome outcome)
{
    if (!outcome.IsSucceeded()) {
        return CompleteTask(
            jobId,
            {std::get<execution_contract::ExecutionFailure>(std::move(outcome.value)), std::move(outcome.message)}
        );
    }
    auto& success = std::get<ExecutionSuccess>(outcome.value);
    auto schema = success.result.Encoding();
    TaskOutcome local{
        TaskSuccess{
            std::move(schema), payload::Payload(std::move(success.result).TakeBytes()), std::move(success.receipt)
        },
        std::move(outcome.message)
    };
    return CompleteTask(jobId, std::move(local));
}

std::variant<payload::PayloadReceiver, ResultStoreFailure> JobRegistry::ReceiveResult(
    const std::string& jobId, PayloadEncoding schema, std::size_t bytes, std::string_view expectedSha256
)
{
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        const auto record = m_table.FindJob(jobId, m_clockNow());
        if (!record || record->state != JobState::kRunning || m_clockNow() >= record->deadline) {
            return ResultStoreFailure{ResultStoreCode::kNotReady, "根任务已经结束或没有结果接收责任"};
        }
        if (schema != record->expectedOutputEncoding || bytes > record->maxResultBytes) {
            return ResultStoreFailure{ResultStoreCode::kInvalidArgument, "根结果 schema 或真实长度不匹配"};
        }
    }
    // 取消可撤销预留；写入者在提交时再次核对同一物理对象，不能恢复已结束任务。
    return payload::PayloadReceiver::BeginReserved(bytes, m_store, jobId, expectedSha256);
}

bool JobRegistry::CompleteTask(const std::string& jobId, TaskOutcome outcome)
{
    std::optional<JobResultMetadata> metadata;
    TaskReport status;
    if (const auto* success = std::get_if<TaskSuccess>(&outcome.value)) {
        metadata = JobResultMetadata{success->resultEncoding, success->result.ByteSize(), success->receipt, {}, {}};
        status = {
            TaskDelivered{success->resultEncoding, success->result.ByteSize(), success->receipt}, outcome.message
        };
    } else {
        status = {std::get<execution_contract::ExecutionFailure>(std::move(outcome.value)), std::move(outcome.message)};
    }
    return CompleteResult(
        jobId, std::move(status), std::move(metadata),
        [this, &jobId, &outcome](JobTimePoint, std::string& error) {
            const auto& body = std::get<TaskSuccess>(outcome.value).result;
            if (body.IsStoredBy(m_store, jobId)) {
                return true;
            }
            auto published = m_store.Publish(
                jobId, body.ByteSize(),
                [&body](
                    std::size_t offset, char* buffer, std::size_t length, std::size_t& received, std::string& message
                ) { return body.Read(offset, buffer, length, received, message); },
                body.Digest()
            );
            if (const auto* failure = std::get_if<ResultStoreFailure>(&published)) {
                error = failure->message;
                return false;
            }
            return true;
        }
    );
}

bool JobRegistry::CompleteResult(
    const std::string& jobId, TaskReport outcome, std::optional<JobResultMetadata> metadata,
    const std::function<bool(JobTimePoint, std::string&)>& publish
)
{
    std::optional<JobRecord> record;
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        record = m_table.BeginCompletion(jobId, m_wallClockNow());
    }
    if (!record) {
        return false;
    }
    auto stage = JobFailureStage::kExecution;
    if (outcome.IsSucceeded() && !metadata) {
        outcome = TaskReport::Failed(ExecutionCode::kInternal, "成功结果缺少完整元数据");
    }
    if (outcome.IsSucceeded() && metadata) {
        if (auto error = ValidateSuccessfulResult(*record, *metadata)) {
            outcome = TaskReport::Failed(ExecutionCode::kInternal, std::move(*error), {}, std::nullopt, true);
        }
    }
    if (m_clockNow() >= record->deadline) {
        stage = JobFailureStage::kDeadline;
        outcome = TaskReport::Failed(
            ExecutionCode::kTimeout, "结果返回时 Job 执行期限已到", {}, std::nullopt, outcome.ExecutionMayContinue()
        );
    }
    if (outcome.IsSucceeded()) {
        std::string error;
        try {
            const bool published = publish(record->deadline, error);
            if (!published) {
                stage = JobFailureStage::kStorage;
                outcome = TaskReport::Failed(ExecutionCode::kInternal, "结果存储发布失败：" + error);
            }
        } catch (const std::exception& exception) {
            stage = JobFailureStage::kStorage;
            outcome =
                TaskReport::Failed(ExecutionCode::kInternal, "结果存储发布异常：" + std::string(exception.what()));
        } catch (...) {
            stage = JobFailureStage::kStorage;
            outcome = TaskReport::Failed(ExecutionCode::kInternal, "结果存储发布发生未知异常");
        }
    }
    const auto now = m_clockNow();
    const auto wallNow = m_wallClockNow();
    if (outcome.IsSucceeded() && now >= record->deadline) {
        stage = JobFailureStage::kDeadline;
        outcome = TaskReport::Failed(ExecutionCode::kTimeout, "结果发布时 Job 执行期限已到");
    }
    if (outcome.IsSucceeded() && metadata) {
        metadata->expiresAt = now + record->resultRetention;
        metadata->expiresAtWall = wallNow + record->resultRetention;
        stage = JobFailureStage::kNone;
    } else {
        metadata.reset();
        m_store.Release(jobId);
    }
    bool committed = false;
    bool discard = false;
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        const auto commitNow = m_clockNow();
        const auto commitWall = m_wallClockNow();
        if (outcome.IsSucceeded() && commitNow >= record->deadline) {
            outcome = TaskReport::Failed(ExecutionCode::kTimeout, "结果提交时 Job 执行期限已到");
            metadata.reset();
            stage = JobFailureStage::kDeadline;
            discard = true;
        } else if (metadata) {
            metadata->expiresAt = commitNow + record->resultRetention;
            metadata->expiresAtWall = commitWall + record->resultRetention;
        }
        committed = m_table.CompleteJob(jobId, outcome, std::move(metadata), stage, commitNow, commitWall);
        discard = discard || (!committed && outcome.IsSucceeded());
    }
    if (discard) {
        m_store.Release(jobId);
    }
    return committed;
}

bool JobRegistry::FailPendingJob(const std::string& jobId)
{
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        if (!m_table.FailPendingJob(jobId, m_clockNow(), m_wallClockNow())) {
            return false;
        }
    }
    m_store.Release(jobId);
    return true;
}
std::optional<JobRecord> JobRegistry::FindJob(const std::string& jobId) const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto now = m_clockNow();
    return m_table.FindJob(jobId, now);
}
JobResultReadResult JobRegistry::AcquireResult(const std::string& jobId)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto now = m_clockNow();
    const auto record = m_table.FindJob(jobId, now);
    if (!record) {
        return JobResultFailure{JobResultCode::kNotFound, "Job 不存在或服务重启后无法识别"};
    }
    if (record->state == JobState::kFailed || record->state == JobState::kTimedOut ||
        record->state == JobState::kCancelled) {
        return JobResultFailure{JobResultCode::kFailed, record->errorMessage};
    }
    if (record->state != JobState::kSucceeded) {
        return JobResultFailure{JobResultCode::kNotReady, "Job 尚未产生可读结果"};
    }
    if (record->resultExpired) {
        return JobResultFailure{JobResultCode::kExpired, "成功结果已超过接纳时承诺的保留期限"};
    }
    auto result = m_store.Acquire(jobId);
    if (auto* lease = std::get_if<JobResultLease>(&result)) {
        return std::move(*lease);
    }
    const auto& failure = std::get<ResultStoreFailure>(result);
    return JobResultFailure{
        failure.code == ResultStoreCode::kCapacity ? JobResultCode::kUnavailable : JobResultCode::kStorageError,
        failure.message
    };
}
bool JobRegistry::UpdateProgress(const std::string& jobId, execution_contract::ExecutionProgress progress)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_table.UpdateProgress(jobId, std::move(progress), m_wallClockNow());
}
std::size_t JobRegistry::JobCount() const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_table.JobCount();
}
JobSweepChange JobRegistry::CleanupTerminalJobs()
{
    JobSweepChange change;
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        change = m_table.Sweep(m_clockNow(), m_wallClockNow());
    }
    for (const auto& jobId : change.releaseResults) {
        m_store.Release(jobId);
    }
    return change;
}
std::chrono::milliseconds JobRegistry::ResultRetention() const noexcept
{
    return m_resultRetention;
}
}  // namespace dcp
