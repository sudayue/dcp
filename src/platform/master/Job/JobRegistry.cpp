#include "JobRegistry.h"

#include <mutex>
#include <utility>

#include "Identity/Uuid.h"

namespace dcp {
namespace {
using execution_contract::ExecutionCode;
using execution_contract::ExecutionOutcome;

std::optional<std::string> ValidateSuccessfulResult(const JobRecord& record, const ExecutionOutcome& outcome)
{
    const auto& payload = outcome.Result();
    if (!(PayloadSchema{payload.schemaId, payload.schemaVersion, payload.encoding} == record.expectedOutput) ||
        payload.data.size() > record.maxResultBytes) {
        return "成功结果合同或大小不符合接纳时的描述";
    }
    const auto& receipt = outcome.Receipt();
    if (!receipt) {
        return "成功结果缺少实际执行回执";
    }
    const auto& selected = record.selection;
    if (receipt->target.pluginId != selected.pluginId || receipt->target.version != selected.version ||
        receipt->target.packageDigest != selected.packageDigest || receipt->operation != selected.operation ||
        !IsValidUuid(receipt->pluginInstanceId)) {
        return "成功结果实际发布、操作或实例身份不匹配";
    }
    return std::nullopt;
}
}  // namespace

JobRegistry::JobRegistry(JobRegistryOptions options, JobResultStore& store)
    : m_clockNow(options.clockNow ? std::move(options.clockNow) : [] { return JobTimePoint::clock::now(); })
    , m_wallClockNow(options.wallClockNow ? std::move(options.wallClockNow)
                                          : [] { return JobWallTimePoint::clock::now(); })
    , m_resultRetention(options.resultRetention)
    , m_table(options)
    , m_store(store)
{
}
std::optional<ResultStoreFailure> JobRegistry::CreatePendingJob(
    const std::string& jobId, const execution_contract::ExecutionInvocation& invocation,
    const PayloadSchema& expectedOutput, JobTimePoint deadline)
{
    const auto now = m_clockNow();
    const auto wallNow = m_wallClockNow();
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    if (deadline <= now) {
        return ResultStoreFailure{ResultStoreCode::kInvalidArgument, "Job 接纳前执行期限已到"};
    }
    if (m_table.FindJob(jobId, now)) {
        return ResultStoreFailure{ResultStoreCode::kDuplicate, "Job 标识重复"};
    }
    if (auto failure = m_store.Reserve(jobId, invocation.maxResultBytes)) {
        return failure;
    }
    try {
        if (m_table.CreatePendingJob(jobId, invocation, expectedOutput, deadline, now, wallNow)) {
            return std::nullopt;
        }
    } catch (...) {
        m_store.Release(jobId);
        throw;
    }
    m_store.Release(jobId);
    return ResultStoreFailure{ResultStoreCode::kCapacity, "Job 元数据容量已满，未到期结果保持可用"};
}
bool JobRegistry::RemovePendingJob(const std::string& jobId)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    if (!m_table.RemovePendingJob(jobId)) {
        return false;
    }
    m_store.Release(jobId);
    return true;
}
bool JobRegistry::MarkRunning(const std::string& jobId)
{
    const auto now = m_clockNow();
    const auto wallNow = m_wallClockNow();
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_table.MarkRunning(jobId, now, wallNow);
}
bool JobRegistry::CompleteJob(const std::string& jobId, ExecutionOutcome outcome)
{
    const auto claimWall = m_wallClockNow();
    std::optional<JobRecord> record;
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        record = m_table.BeginCompletion(jobId, claimWall);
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
        outcome = ExecutionOutcome::Failed(ExecutionCode::kTimeout, "结果返回时 Job 执行期限已到", {}, std::nullopt,
                                           outcome.ExecutionMayContinue());
    }
    if (outcome.IsSucceeded()) {
        std::string error;
        try {
            if (!m_store.Publish(jobId, outcome.ResultData(), error)) {
                stage = JobFailureStage::kStorage;
                outcome = ExecutionOutcome::Failed(ExecutionCode::kInternal, "结果存储发布失败：" + error);
            }
        } catch (const std::exception& exception) {
            stage = JobFailureStage::kStorage;
            outcome = ExecutionOutcome::Failed(ExecutionCode::kInternal,
                                               "结果存储发布异常：" + std::string(exception.what()));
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
        const auto& payload = outcome.Result();
        const auto& receipt = outcome.Receipt();
        if (receipt) {
            metadata = JobResultMetadata{{payload.schemaId, payload.schemaVersion, payload.encoding},
                                         payload.data.size(),
                                         *receipt,
                                         now + record->resultRetention,
                                         wallNow + record->resultRetention};
            stage = JobFailureStage::kNone;
        }
    } else {
        m_store.Release(jobId);
    }
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_table.CompleteJob(jobId, outcome, std::move(metadata), stage, now, wallNow);
}
bool JobRegistry::FailPendingJob(const std::string& jobId)
{
    const auto now = m_clockNow();
    const auto wallNow = m_wallClockNow();
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    if (!m_table.FailPendingJob(jobId, now, wallNow)) {
        return false;
    }
    m_store.Release(jobId);
    return true;
}
std::optional<JobRecord> JobRegistry::FindJob(const std::string& jobId) const
{
    const auto now = m_clockNow();
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_table.FindJob(jobId, now);
}
JobResultReadResult JobRegistry::AcquireResult(const std::string& jobId)
{
    const auto now = m_clockNow();
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto record = m_table.FindJob(jobId, now);
    if (!record) {
        return JobResultFailure{JobResultCode::kNotFound, "Job 不存在或服务重启后无法识别"};
    }
    if (record->state == JobState::kFailed || record->state == JobState::kTimedOut) {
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
        failure.message};
}
std::size_t JobRegistry::JobCount() const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_table.JobCount();
}
JobSweepChange JobRegistry::CleanupTerminalJobs()
{
    const auto now = m_clockNow();
    const auto wallNow = m_wallClockNow();
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    auto change = m_table.Sweep(now, wallNow);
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
