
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

std::optional<std::string> ValidateSuccessfulResult(const JobRecord& record, const ExecutionOutcome& outcome)
{
    const auto& success = std::get<ExecutionSuccess>(outcome.value);
    const auto& payload = success.result;
    if (payload.Schema() != record.expectedOutput || payload.ByteSize() > record.maxResultBytes) {
        return "成功结果合同或大小不符合接纳时的描述";
    }
    const auto& receipt = success.receipt;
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

JobRegistry::JobRegistry(JobRegistryOptions options, JobResultStore& store, ResultReader readResult)
    : m_clockNow(options.clockNow ? std::move(options.clockNow) : [] { return JobTimePoint::clock::now(); })
    , m_wallClockNow(
          options.wallClockNow ? std::move(options.wallClockNow) : [] { return JobWallTimePoint::clock::now(); }
      )
    , m_resultRetention(options.resultRetention)
    , m_table(options)
    , m_store(store)
    , m_readResult(std::move(readResult))
{
}
std::optional<ResultStoreFailure> JobRegistry::CreatePendingJob(
    const std::string& jobId, const execution_contract::ExecutionCall& invocation, const PayloadSchema& expectedOutput,
    JobTimePoint deadline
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
        } else if (!m_table.CreatePendingJob(jobId, invocation, expectedOutput, deadline, now, wallNow)) {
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
bool JobRegistry::PublishResult(
    const std::string& jobId, execution_contract::ExecutionPayload& payload, JobTimePoint deadline, std::string& error
)
{
    if (payload.IsInline()) {
        auto publication = m_store.Publish(jobId, payload.InlineData());
        if (const auto* failure = std::get_if<BlobFailure>(&publication)) {
            error = failure->message;
            return false;
        }
        return true;
    }
    if (!m_readResult) {
        error = "Job 未装配引用结果读取端口";
        return false;
    }
    const auto stop = [this, jobId] {
        const auto currentJob = FindJob(jobId);
        return !currentJob || currentJob->state != JobState::kPublishing;
    };
    auto acquired = m_readResult(*payload.Reference(), deadline, stop);
    if (const auto* failure = std::get_if<data::DataFailure>(&acquired)) {
        error = failure->message;
        return false;
    }
    auto& lease = std::get<data::DataReadLease>(acquired);
    if (lease.Reference() != *payload.Reference()) {
        error = "Job 读取租约与成功结果的数据身份不符";
        return false;
    }
    auto publication = m_store.Publish(
        jobId, payload.ByteSize(),
        [&lease](std::size_t offset, char* buffer, std::size_t length, std::size_t& read, std::string& message) {
            if (auto failure = lease.Read(offset, buffer, length, read)) {
                message = failure->message;
                return false;
            }
            return true;
        },
        lease.Reference().sha256
    );
    if (const auto* failure = std::get_if<BlobFailure>(&publication)) {
        error = failure->message;
        return false;
    }
    if (auto consumption = payload.TakeConsumption()) {
        if (lease.ConfirmConsumption(std::move(*consumption))) {
            WARNLOG("最终文件发布后的数据消费确认失败，由发布期限回收兜底");
        }
    }
    return true;
}

bool JobRegistry::CompleteJob(const std::string& jobId, ExecutionOutcome outcome)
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
    if (outcome.IsSucceeded()) {
        if (auto error = ValidateSuccessfulResult(*record, outcome)) {
            outcome = ExecutionOutcome::Failed(ExecutionCode::kInternal, std::move(*error), {}, std::nullopt, true);
        }
    }
    if (m_clockNow() >= record->deadline) {
        stage = JobFailureStage::kDeadline;
        outcome = ExecutionOutcome::Failed(
            ExecutionCode::kTimeout, "结果返回时 Job 执行期限已到", {}, std::nullopt, outcome.ExecutionMayContinue()
        );
    }
    if (outcome.IsSucceeded()) {
        std::string error;
        try {
            const bool published =
                PublishResult(jobId, std::get<ExecutionSuccess>(outcome.value).result, record->deadline, error);
            if (!published) {
                stage = JobFailureStage::kStorage;
                outcome = ExecutionOutcome::Failed(ExecutionCode::kInternal, "结果存储发布失败：" + error);
            }
        } catch (const std::exception& exception) {
            stage = JobFailureStage::kStorage;
            outcome = ExecutionOutcome::Failed(
                ExecutionCode::kInternal, "结果存储发布异常：" + std::string(exception.what())
            );
        } catch (...) {
            stage = JobFailureStage::kStorage;
            outcome = ExecutionOutcome::Failed(ExecutionCode::kInternal, "结果存储发布发生未知异常");
        }
    }
    const auto now = m_clockNow();
    const auto wallNow = m_wallClockNow();
    if (outcome.IsSucceeded() && now >= record->deadline) {
        stage = JobFailureStage::kDeadline;
        outcome = ExecutionOutcome::Failed(ExecutionCode::kTimeout, "结果发布时 Job 执行期限已到");
    }
    std::optional<JobResultMetadata> metadata;
    if (outcome.IsSucceeded()) {
        const auto& success = std::get<ExecutionSuccess>(outcome.value);
        const auto& payload = success.result;
        const auto& receipt = success.receipt;
        {
            metadata = JobResultMetadata{
                payload.Schema(), payload.ByteSize(), receipt, now + record->resultRetention,
                wallNow + record->resultRetention
            };
            stage = JobFailureStage::kNone;
        }
    } else {
        m_store.Release(jobId);
    }
    bool committed = false;
    bool discard = false;
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        const auto commitNow = m_clockNow();
        const auto commitWall = m_wallClockNow();
        if (outcome.IsSucceeded() && commitNow >= record->deadline) {
            outcome = ExecutionOutcome::Failed(ExecutionCode::kTimeout, "结果提交时 Job 执行期限已到");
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
