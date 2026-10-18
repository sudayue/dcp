#include <chrono>
#include <optional>
#include <stdexcept>
#include <string>

#include <gtest/gtest.h>

#include "job/JobTable.h"
#include "support/InvocationTestSupport.h"
#include "support/JobTestSupport.h"

namespace dcp {
namespace {
using namespace std::chrono_literals;
PreparedRootCall WithDeadline(PreparedRootCall call, JobTimePoint deadline)
{
    call.deadline = deadline;
    return call;
}
constexpr auto kOutput = execution_contract::PayloadEncoding::kProtobuf;
TaskReport DeliveredResult()
{
    const auto invocation = test::MakeJobInvocation();
    return {
        TaskDelivered{
            kOutput, 6, {invocation.selected.selection.release, "binary.copy", "00000000-0000-4000-8000-000000000001"}
        },
        {}
    };
}
JobTableOptions Options()
{
    JobTableOptions options;
    options.resultRetention = 20ms;
    options.failureRetention = 10ms;
    options.tombstoneRetention = 10ms;
    options.maxAdmittedJobs = 2;
    return options;
}
JobRecord Find(const JobTable& table, const std::string& id, JobTimePoint now)
{
    auto record = table.FindJob(id, now);
    if (!record) {
        throw std::runtime_error("Job 测试记录不存在");
    }
    return *record;
}
TEST(JobTableTest, BoundedProgressCannotClaimPublishingOrCompleteBeforeAtomicPublication)
{
    JobTable table(Options());
    const JobTimePoint now{};
    const auto invocation = test::MakeJobInvocation();
    ASSERT_TRUE(table.CreatePendingJob("progress", WithDeadline(test::MakeJobInvocation(), now + 1s), now));
    EXPECT_TRUE(table.UpdateProgress("progress", {"Preparing", 1, 3, 2}));
    EXPECT_FALSE(table.UpdateProgress("progress", {"Preparing", 0, 3, 1}));
    EXPECT_FALSE(table.UpdateProgress("progress", {std::string(129, 'x'), 0, 0}));
    EXPECT_FALSE(table.UpdateProgress("progress", {"Preparing", 4, 3}));
    EXPECT_FALSE(table.UpdateProgress("progress", {"Complete", 3, 3}));
    EXPECT_EQ(Find(table, "progress", now).progress.stage, "Preparing");
    EXPECT_EQ(Find(table, "progress", now).progress.completed, 1U);
    ASSERT_TRUE(table.MarkRunning("progress", now));
    ASSERT_TRUE(table.UpdateProgress("progress", {"Calculating", 3, 3, 3}));
    ASSERT_TRUE(table.BeginCompletion("progress"));
    EXPECT_EQ(Find(table, "progress", now).progress.stage, "Publishing");
    EXPECT_FALSE(table.UpdateProgress("progress", {"Calculating", 2, 3}));
    const JobResultMetadata result{kOutput, 6, {invocation.selected.selection.release, "binary.copy", "instance"}, {}};
    ASSERT_TRUE(table.CompleteJob("progress", DeliveredResult(), result, JobFailureStage::kNone, now));
    EXPECT_EQ(Find(table, "progress", now).progress.stage, "Complete");
    EXPECT_EQ(Find(table, "progress", now).progress.completed, 3U);
    EXPECT_FALSE(table.UpdateProgress("progress", {"Calculating", 1, 3}));
    EXPECT_FALSE(table.CancelJob("progress", now));
    EXPECT_EQ(Find(table, "progress", now).progress.stage, "Complete");
}
TEST(JobTableTest, PublishingCancellationAndTimeoutKeepTheirTerminalProgress)
{
    JobTable table(Options());
    const JobTimePoint now{};
    ASSERT_TRUE(table.CreatePendingJob("cancel", WithDeadline(test::MakeJobInvocation(), now + 1s), now));
    ASSERT_TRUE(table.BeginCompletion("cancel"));
    ASSERT_TRUE(table.CancelJob("cancel", now));
    EXPECT_EQ(Find(table, "cancel", now).progress.stage, "Cancelled");
    EXPECT_FALSE(table.UpdateProgress("cancel", {"Complete", 1, 1}));
    ASSERT_TRUE(table.CreatePendingJob("timeout", WithDeadline(test::MakeJobInvocation(), now + 1ms), now));
    table.Sweep(now + 2ms);
    EXPECT_EQ(Find(table, "timeout", now).progress.stage, "TimedOut");
}
TEST(JobTableTest, AdmissionReservesMetadataAndNeverEvictsUnexpiredResult)
{
    JobTable table(Options());
    const JobTimePoint now{};
    const auto invocation = test::MakeJobInvocation();
    ASSERT_TRUE(table.CreatePendingJob("a", WithDeadline(test::MakeJobInvocation(), now + 1s), now));
    ASSERT_TRUE(table.BeginCompletion("a"));
    const JobResultMetadata result{kOutput, 6, {invocation.selected.selection.release, "binary.copy", "instance"}, {}};
    ASSERT_TRUE(table.CompleteJob("a", DeliveredResult(), result, JobFailureStage::kNone, now));
    ASSERT_TRUE(table.CreatePendingJob("b", WithDeadline(test::MakeJobInvocation(), now + 1s), now));
    EXPECT_FALSE(table.CreatePendingJob("c", WithDeadline(test::MakeJobInvocation(), now + 1s), now));
    EXPECT_EQ(Find(table, "a", now).state, JobState::kSucceeded);
    EXPECT_TRUE(table.RemovePendingJob("b"));
    EXPECT_TRUE(table.CreatePendingJob("c", WithDeadline(test::MakeJobInvocation(), now + 1s), now));
}
TEST(JobTableTest, CompletionClaimIsUniqueAndIgnoresLateCallbacks)
{
    JobTable table(Options());
    const JobTimePoint now{};
    ASSERT_TRUE(table.CreatePendingJob("a", WithDeadline(test::MakeJobInvocation(), now + 1s), now));
    EXPECT_FALSE(table.CompleteJob("a", DeliveredResult(), std::nullopt, JobFailureStage::kNone, now));
    ASSERT_TRUE(table.MarkRunning("a", now));
    ASSERT_TRUE(table.BeginCompletion("a"));
    EXPECT_FALSE(table.BeginCompletion("a"));
    const auto failed = TaskReport::Failed(execution_contract::ExecutionCode::kExecutionFailed, "算法失败");
    ASSERT_TRUE(table.CompleteJob("a", failed, std::nullopt, JobFailureStage::kExecution, now));
    EXPECT_FALSE(table.BeginCompletion("a"));
    EXPECT_FALSE(table.MarkRunning("a", now));
    EXPECT_EQ(Find(table, "a", now).errorMessage, "算法失败");
}
TEST(JobTableTest, QueuedAndRunningDeadlineDistinguishPossibleContinuedExecution)
{
    JobTable table(Options());
    const JobTimePoint now{};
    ASSERT_TRUE(table.CreatePendingJob("queued", WithDeadline(test::MakeJobInvocation(), now + 2ms), now));
    ASSERT_TRUE(table.CreatePendingJob("running", WithDeadline(test::MakeJobInvocation(), now + 2ms), now));
    ASSERT_TRUE(table.MarkRunning("running", now));
    EXPECT_FALSE(table.MarkRunning("queued", now + 2ms));
    const auto change = table.Sweep(now + 2ms);
    EXPECT_EQ(change.timedOutJobs, 2U);
    EXPECT_EQ(change.releaseResults.size(), 2U);
    EXPECT_FALSE(Find(table, "queued", now + 2ms).executionMayContinue);
    EXPECT_TRUE(Find(table, "running", now + 2ms).executionMayContinue);
    EXPECT_FALSE(table.BeginCompletion("running"));
}
TEST(JobTableTest, LogicalExpiryIsVisibleBeforeSweepAndTombstoneEndsAfterPromisedExpiry)
{
    JobTable table(Options());
    const JobTimePoint now{};
    const auto invocation = test::MakeJobInvocation();
    ASSERT_TRUE(table.CreatePendingJob("a", WithDeadline(test::MakeJobInvocation(), now + 1s), now));
    ASSERT_TRUE(table.BeginCompletion("a"));
    const JobResultMetadata result{kOutput, 6, {invocation.selected.selection.release, "binary.copy", "instance"}, {}};
    ASSERT_TRUE(table.CompleteJob("a", DeliveredResult(), result, JobFailureStage::kNone, now));
    EXPECT_FALSE(Find(table, "a", now + 19ms).resultExpired);
    EXPECT_TRUE(Find(table, "a", now + 20ms).resultExpired);
    EXPECT_EQ(table.Sweep(now + 21ms).releaseResults.size(), 1U);
    EXPECT_EQ(Find(table, "a", now + 21ms).state, JobState::kSucceeded);
    EXPECT_EQ(table.Sweep(now + 30ms).removedRecords, 1U);
    EXPECT_FALSE(table.FindJob("a", now + 30ms));
}
TEST(JobTableTest, ResultRetentionStartsAtCommitAndUsesTheFrozenTablePolicy)
{
    JobTable table(Options());
    const JobTimePoint acceptedAt{};
    ASSERT_TRUE(table.CreatePendingJob("a", WithDeadline(test::MakeJobInvocation(), acceptedAt + 1s), acceptedAt));
    ASSERT_TRUE(table.MarkRunning("a", acceptedAt));
    ASSERT_TRUE(table.BeginCompletion("a"));
    const auto delivered = DeliveredResult();
    const auto& result = std::get<TaskDelivered>(delivered.value);
    // 接收方传来的暂存到期点不能成为保留策略来源。
    JobResultMetadata metadata{result.encoding, result.size, result.receipt, acceptedAt + 1h};
    const auto committedAt = acceptedAt + 5ms;
    ASSERT_TRUE(table.CompleteJob("a", delivered, metadata, JobFailureStage::kNone, committedAt));
    const auto record = Find(table, "a", committedAt);
    ASSERT_TRUE(record.result);
    EXPECT_EQ(record.result->expiresAt, committedAt + 20ms);
    EXPECT_FALSE(Find(table, "a", committedAt + 19ms).resultExpired);
    EXPECT_TRUE(Find(table, "a", committedAt + 20ms).resultExpired);
    EXPECT_EQ(table.Sweep(committedAt + 20ms).releaseResults.size(), 1U);
    EXPECT_EQ(table.Sweep(committedAt + 30ms).removedRecords, 1U);
}

TEST(JobTableTest, FailureMetadataIsBoundedAndCleanupIsBatched)
{
    auto options = Options();
    options.maxErrorMessageSize = 3;
    options.maxDiagnosticSize = 4;
    options.cleanupBatchSize = 1;
    JobTable table(options);
    const JobTimePoint now{};
    for (const auto* id : {"a", "b"}) {
        ASSERT_TRUE(table.CreatePendingJob(id, WithDeadline(test::MakeJobInvocation(), now + 1ms), now));
        ASSERT_TRUE(table.BeginCompletion(id));
        const auto failed =
            TaskReport::Failed(execution_contract::ExecutionCode::kExecutionFailed, "long error", "diagnostics", 17);
        ASSERT_TRUE(table.CompleteJob(id, failed, std::nullopt, JobFailureStage::kExecution, now));
    }
    EXPECT_EQ(Find(table, "a", now).errorMessage, "lon");
    EXPECT_EQ(Find(table, "a", now).diagnostics, "diag");
    EXPECT_EQ(Find(table, "a", now).externalCode, 17);
    EXPECT_EQ(table.Sweep(now + 10ms).removedRecords, 1U);
    EXPECT_EQ(table.JobCount(), 1U);
    EXPECT_EQ(table.Sweep(now + 10ms).removedRecords, 1U);
}
TEST(JobTableTest, DeploymentMustProvideFinitePositiveRetention)
{
    EXPECT_THROW(JobTable{JobTableOptions{}}, std::invalid_argument);
    auto options = Options();
    options.resultRetention = std::chrono::hours(24 * 366);
    EXPECT_THROW(JobTable{options}, std::invalid_argument);
    options = Options();
    options.tombstoneRetention = 0ms;
    EXPECT_THROW(JobTable{options}, std::invalid_argument);
}

TEST(JobTableTest, PublishingRetainsDeadlineAndLateSuccessCannotCommit)
{
    JobTable table(Options());
    const JobTimePoint now{};
    const auto invocation = test::MakeJobInvocation();
    ASSERT_TRUE(table.CreatePendingJob("a", WithDeadline(test::MakeJobInvocation(), now + 5ms), now));
    ASSERT_TRUE(table.BeginCompletion("a"));
    const JobResultMetadata result{kOutput, 6, {invocation.selected.selection.release, "binary.copy", "instance"}, {}};
    EXPECT_FALSE(table.CompleteJob("a", DeliveredResult(), result, JobFailureStage::kNone, now + 5ms));
    EXPECT_EQ(table.Sweep(now + 5ms).timedOutJobs, 1U);
    EXPECT_EQ(Find(table, "a", now + 5ms).state, JobState::kTimedOut);
}

}  // namespace
}  // namespace dcp
