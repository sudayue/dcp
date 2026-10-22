#include <chrono>
#include <optional>
#include <stdexcept>
#include <string>
#include <variant>

#include <gtest/gtest.h>

#include "job/JobTable.h"
#include "support/InvocationTestSupport.h"
#include "support/JobTestSupport.h"

namespace dcp {
namespace {
using namespace std::chrono_literals;
using execution_contract::ExecutionCode;
using execution_contract::ExecutionFact;
PreparedRootCall WithDeadline(PreparedRootCall call, JobTimePoint deadline)
{
    call.deadline = deadline;
    return call;
}
constexpr auto kOutput = execution_contract::PayloadEncoding::kProtobuf;
TaskDelivered DeliveredResult()
{
    const auto invocation = test::MakeJobInvocation();
    return {kOutput, 6, {invocation.selected.selection.release, "binary.copy", "00000000-0000-4000-8000-000000000001"}};
}
TaskReport DeliveredEvidence()
{
    return {DeliveredResult(), {}};
}
JobFailure FailedResult(ExecutionFact fact = ExecutionFact::kUnspecified)
{
    return {
        execution_contract::ExecutionFailure::Create(ExecutionCode::kExecutionFailed, {}, std::nullopt, fact),
        "算法失败", JobFailureStage::kExecution
    };
}
TaskReport FailedEvidence(ExecutionFact fact)
{
    const auto result = FailedResult(fact);
    return {result.execution, result.message};
}
JobTableOptions Options()
{
    JobTableOptions options;
    options.failureRetention = 10ms;
    options.tombstoneRetention = 10ms;
    options.maxAdmittedJobs = 2;
    return options;
}
JobUtcTimePoint Utc(JobTimePoint now)
{
    return JobUtcTimePoint(std::chrono::seconds(1700000000)) +
           std::chrono::duration_cast<JobUtcTimePoint::duration>(now.time_since_epoch());
}
bool Complete(JobTable& table, const std::string& id, JobCompletion completion, JobTimePoint now)
{
    return table.CompleteJob(id, std::move(completion), now, JobResultExpiry{now + 20ms, Utc(now + 20ms)});
}
JobSweepChange Sweep(JobTable& table, JobTimePoint now)
{
    return table.Sweep(now, Utc(now));
}
JobRecord Find(const JobTable& table, const std::string& id, JobTimePoint now)
{
    auto record = table.FindJob(id, Utc(now));
    if (!record) {
        throw std::runtime_error("Job 测试记录不存在");
    }
    return *record;
}
TEST(JobTableTest, SuccessfulMetadataExistsOnlyAfterAtomicPublication)
{
    JobTable table(Options());
    const JobTimePoint now{};
    ASSERT_TRUE(table.CreatePendingJob("a", WithDeadline(test::MakeJobInvocation(), now + 1s), now));
    EXPECT_EQ(Find(table, "a", now).State(), JobState::kPending);
    ASSERT_TRUE(table.MarkRunning("a", now));
    EXPECT_EQ(Find(table, "a", now).State(), JobState::kRunning);
    EXPECT_FALSE(Find(table, "a", now).Result());
    ASSERT_TRUE(table.BeginCompletion("a", DeliveredEvidence()));
    const auto publishing = Find(table, "a", now);
    EXPECT_EQ(publishing.State(), JobState::kPublishing);
    EXPECT_FALSE(publishing.Result());
    EXPECT_FALSE(publishing.Failure());
    ASSERT_TRUE(Complete(table, "a", DeliveredResult(), now));
    const auto completed = Find(table, "a", now);
    EXPECT_EQ(completed.State(), JobState::kSucceeded);
    ASSERT_TRUE(completed.Result());
    EXPECT_EQ(completed.Result()->encoding, kOutput);
    EXPECT_EQ(completed.Result()->size, 6U);
    EXPECT_EQ(completed.Result()->receipt, DeliveredResult().receipt);
    EXPECT_FALSE(completed.Failure());
    EXPECT_FALSE(table.CancelJob("a", now));
}
TEST(JobTableTest, PublishingTerminationPreservesKnownExecutionFactForEveryReason)
{
    const JobTimePoint now{};
    for (const auto fact : {ExecutionFact::kMayContinue, ExecutionFact::kNotStarted, ExecutionFact::kUnspecified}) {
        for (const auto reason : {ExecutionCode::kCancelled, ExecutionCode::kTimeout, ExecutionCode::kStopping}) {
            JobTable table(Options());
            ASSERT_TRUE(table.CreatePendingJob("a", WithDeadline(test::MakeJobInvocation(), now + 1s), now));
            ASSERT_TRUE(table.MarkRunning("a", now));
            ASSERT_TRUE(table.BeginCompletion("a", FailedEvidence(fact)));
            ASSERT_TRUE(table.CancelJob("a", now, reason));
            const auto record = Find(table, "a", now);
            ASSERT_TRUE(record.Failure());
            EXPECT_EQ(record.Failure()->execution.fact, fact);
            EXPECT_EQ(record.Failure()->execution.code, reason);
            EXPECT_FALSE(record.Result());
            EXPECT_FALSE(Complete(table, "a", FailedResult(fact), now));
        }
    }
}
TEST(JobTableTest, PublishingSweepUsesTheSameKnownFactAsExplicitTimeout)
{
    const JobTimePoint now{};
    for (const auto fact : {ExecutionFact::kMayContinue, ExecutionFact::kNotStarted, ExecutionFact::kUnspecified}) {
        JobTable table(Options());
        for (const auto* id : {"sweep", "cancel"}) {
            ASSERT_TRUE(table.CreatePendingJob(id, WithDeadline(test::MakeJobInvocation(), now + 1ms), now));
            ASSERT_TRUE(table.MarkRunning(id, now));
            ASSERT_TRUE(table.BeginCompletion(id, FailedEvidence(fact)));
        }
        ASSERT_TRUE(table.CancelJob("cancel", now + 1ms, ExecutionCode::kTimeout));
        EXPECT_EQ(Sweep(table, now + 1ms).timedOutJobs, 1U);
        const auto swept = Find(table, "sweep", now + 1ms);
        const auto cancelled = Find(table, "cancel", now + 1ms);
        ASSERT_TRUE(swept.Failure());
        ASSERT_TRUE(cancelled.Failure());
        EXPECT_EQ(swept.Failure()->execution.fact, fact);
        EXPECT_EQ(swept.Failure()->execution, cancelled.Failure()->execution);
        EXPECT_EQ(swept.Failure()->stage, JobFailureStage::kDeadline);
    }
}
TEST(JobTableTest, PublicationFailureCannotOverwriteTheRegisteredExecutionFact)
{
    const JobTimePoint now{};
    for (const auto fact : {ExecutionFact::kMayContinue, ExecutionFact::kNotStarted, ExecutionFact::kUnspecified}) {
        JobTable table(Options());
        ASSERT_TRUE(table.CreatePendingJob("a", WithDeadline(test::MakeJobInvocation(), now + 1s), now));
        ASSERT_TRUE(table.MarkRunning("a", now));
        ASSERT_TRUE(table.BeginCompletion("a", FailedEvidence(fact)));
        JobFailure storageFailure{
            execution_contract::ExecutionFailure::Create(ExecutionCode::kInternal), "收尾失败",
            JobFailureStage::kStorage
        };
        ASSERT_TRUE(Complete(table, "a", std::move(storageFailure), now));
        const auto record = Find(table, "a", now);
        ASSERT_TRUE(record.Failure());
        EXPECT_EQ(record.Failure()->execution.fact, fact);
        EXPECT_EQ(record.Failure()->stage, JobFailureStage::kStorage);
        EXPECT_EQ(record.Failure()->execution.code, ExecutionCode::kInternal);
    }
}
TEST(JobTableTest, ReturnedSuccessDoesNotBecomeMayContinueWhenPublicationIsTerminated)
{
    const JobTimePoint now{};
    JobTable table(Options());
    for (const auto* id : {"cancel", "timeout"}) {
        ASSERT_TRUE(table.CreatePendingJob(id, WithDeadline(test::MakeJobInvocation(), now + 1ms), now));
        ASSERT_TRUE(table.MarkRunning(id, now));
        ASSERT_TRUE(table.BeginCompletion(id, DeliveredEvidence()));
    }
    ASSERT_TRUE(table.CancelJob("cancel", now));
    EXPECT_EQ(Sweep(table, now + 1ms).timedOutJobs, 1U);
    EXPECT_FALSE(Find(table, "cancel", now).ExecutionMayContinue());
    EXPECT_FALSE(Find(table, "timeout", now).ExecutionMayContinue());
}
TEST(JobTableTest, AdmissionReservesMetadataAndNeverEvictsUnexpiredResult)
{
    JobTable table(Options());
    const JobTimePoint now{};
    ASSERT_TRUE(table.CreatePendingJob("a", WithDeadline(test::MakeJobInvocation(), now + 1s), now));
    ASSERT_TRUE(table.BeginCompletion("a", DeliveredEvidence()));
    ASSERT_TRUE(Complete(table, "a", DeliveredResult(), now));
    ASSERT_TRUE(table.CreatePendingJob("b", WithDeadline(test::MakeJobInvocation(), now + 1s), now));
    EXPECT_FALSE(table.CreatePendingJob("c", WithDeadline(test::MakeJobInvocation(), now + 1s), now));
    EXPECT_EQ(Find(table, "a", now).State(), JobState::kSucceeded);
    EXPECT_TRUE(table.RemovePendingJob("b"));
    EXPECT_TRUE(table.CreatePendingJob("c", WithDeadline(test::MakeJobInvocation(), now + 1s), now));
}
TEST(JobTableTest, CompletionClaimIsUniqueAndIgnoresLateCallbacks)
{
    JobTable table(Options());
    const JobTimePoint now{};
    ASSERT_TRUE(table.CreatePendingJob("a", WithDeadline(test::MakeJobInvocation(), now + 1s), now));
    EXPECT_FALSE(Complete(table, "a", DeliveredResult(), now));
    ASSERT_TRUE(table.MarkRunning("a", now));
    ASSERT_TRUE(table.BeginCompletion("a", FailedEvidence(ExecutionFact::kUnspecified)));
    EXPECT_FALSE(table.BeginCompletion("a", DeliveredEvidence()));
    EXPECT_FALSE(Complete(table, "a", DeliveredResult(), now));
    ASSERT_TRUE(Complete(table, "a", FailedResult(), now));
    EXPECT_FALSE(table.BeginCompletion("a", DeliveredEvidence()));
    EXPECT_FALSE(table.MarkRunning("a", now));
    const auto record = Find(table, "a", now);
    ASSERT_TRUE(record.Failure());
    EXPECT_EQ(record.Failure()->message, "算法失败");
}
TEST(JobTableTest, SuccessfulPublicationMustMatchTheClaimedResult)
{
    JobTable table(Options());
    const JobTimePoint now{};
    ASSERT_TRUE(table.CreatePendingJob("a", WithDeadline(test::MakeJobInvocation(), now + 1s), now));
    ASSERT_TRUE(table.BeginCompletion("a", DeliveredEvidence()));
    auto changed = DeliveredResult();
    changed.size += 1;
    EXPECT_FALSE(Complete(table, "a", changed, now));
    changed = DeliveredResult();
    changed.receipt.operation = "other";
    EXPECT_FALSE(Complete(table, "a", changed, now));
    EXPECT_EQ(Find(table, "a", now).State(), JobState::kPublishing);
    ASSERT_TRUE(Complete(table, "a", DeliveredResult(), now));
}

TEST(JobTableTest, LatePublicationCannotCommitToAReusedJobIdWithAnotherReservationToken)
{
    JobTable table(Options());
    const JobTimePoint now{};
    ASSERT_TRUE(table.CreatePendingJob("same", WithDeadline(test::MakeJobInvocation(), now + 1s), now, "old"));
    ASSERT_TRUE(table.BeginCompletion("same", DeliveredEvidence()));
    ASSERT_TRUE(table.CancelJob("same", now));
    ASSERT_EQ(Sweep(table, now + 10ms).removedRecords, 1U);
    ASSERT_TRUE(table.CreatePendingJob("same", WithDeadline(test::MakeJobInvocation(), now + 1s), now + 10ms, "new"));
    ASSERT_TRUE(table.BeginCompletion("same", DeliveredEvidence()));
    const JobResultExpiry expiry{now + 30ms, Utc(now + 30ms)};
    EXPECT_FALSE(table.CompleteJob("same", DeliveredResult(), now + 10ms, expiry, "old"));
    EXPECT_EQ(Find(table, "same", now + 10ms).State(), JobState::kPublishing);
    EXPECT_TRUE(table.CompleteJob("same", DeliveredResult(), now + 10ms, expiry, "new"));
}
TEST(JobTableTest, QueuedAndRunningDeadlineDistinguishPossibleContinuedExecution)
{
    JobTable table(Options());
    const JobTimePoint now{};
    ASSERT_TRUE(table.CreatePendingJob("queued", WithDeadline(test::MakeJobInvocation(), now + 2ms), now));
    ASSERT_TRUE(table.CreatePendingJob("running", WithDeadline(test::MakeJobInvocation(), now + 2ms), now));
    ASSERT_TRUE(table.MarkRunning("running", now));
    EXPECT_FALSE(table.MarkRunning("queued", now + 2ms));
    const auto change = Sweep(table, now + 2ms);
    EXPECT_EQ(change.timedOutJobs, 2U);
    EXPECT_EQ(change.releaseResults.size(), 2U);
    EXPECT_FALSE(Find(table, "queued", now + 2ms).ExecutionMayContinue());
    EXPECT_EQ(Find(table, "queued", now + 2ms).Failure()->execution.fact, ExecutionFact::kNotStarted);
    EXPECT_TRUE(Find(table, "running", now + 2ms).ExecutionMayContinue());
    EXPECT_FALSE(table.BeginCompletion("running", DeliveredEvidence()));
}
TEST(JobTableTest, LogicalExpiryIsVisibleBeforeSweepAndTombstoneEndsAfterPromisedExpiry)
{
    JobTable table(Options());
    const JobTimePoint now{};
    ASSERT_TRUE(table.CreatePendingJob("a", WithDeadline(test::MakeJobInvocation(), now + 1s), now));
    ASSERT_TRUE(table.BeginCompletion("a", DeliveredEvidence()));
    ASSERT_TRUE(Complete(table, "a", DeliveredResult(), now));
    EXPECT_FALSE(Find(table, "a", now + 19ms).ResultExpired());
    EXPECT_TRUE(Find(table, "a", now + 20ms).ResultExpired());
    EXPECT_EQ(Sweep(table, now + 21ms).releaseResults.size(), 1U);
    EXPECT_EQ(Find(table, "a", now + 21ms).State(), JobState::kSucceeded);
    EXPECT_EQ(Sweep(table, now + 30ms).removedRecords, 1U);
    EXPECT_FALSE(table.FindJob("a", Utc(now + 30ms)));
}
TEST(JobTableTest, ResultExpiryUsesTheStorageCommitInsteadOfComputingAnotherRetention)
{
    JobTable table(Options());
    const JobTimePoint acceptedAt{};
    ASSERT_TRUE(table.CreatePendingJob("a", WithDeadline(test::MakeJobInvocation(), acceptedAt + 1s), acceptedAt));
    ASSERT_TRUE(table.MarkRunning("a", acceptedAt));
    ASSERT_TRUE(table.BeginCompletion("a", DeliveredEvidence()));
    const auto committedAt = acceptedAt + 5ms;
    ASSERT_TRUE(Complete(table, "a", DeliveredResult(), committedAt));
    const auto record = Find(table, "a", committedAt);
    ASSERT_TRUE(record.Result());
    EXPECT_EQ(record.Result()->expiresAt, committedAt + 20ms);
    EXPECT_FALSE(Find(table, "a", committedAt + 19ms).ResultExpired());
    EXPECT_TRUE(Find(table, "a", committedAt + 20ms).ResultExpired());
    EXPECT_EQ(Sweep(table, committedAt + 20ms).releaseResults.size(), 1U);
    EXPECT_EQ(Sweep(table, committedAt + 30ms).removedRecords, 1U);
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
        auto failed = FailedResult();
        failed.message = "long error";
        failed.execution.diagnostics = "diagnostics";
        failed.execution.externalCode = 17;
        ASSERT_TRUE(table.BeginCompletion(id, {failed.execution, failed.message}));
        ASSERT_TRUE(Complete(table, id, failed, now));
    }
    const auto record = Find(table, "a", now);
    ASSERT_TRUE(record.Failure());
    EXPECT_EQ(record.Failure()->message, "lon");
    EXPECT_EQ(record.Failure()->execution.diagnostics, "diag");
    EXPECT_EQ(record.Failure()->execution.externalCode, 17);
    EXPECT_EQ(Sweep(table, now + 10ms).removedRecords, 1U);
    EXPECT_EQ(table.JobCount(), 1U);
    EXPECT_EQ(Sweep(table, now + 10ms).removedRecords, 1U);
}
TEST(JobTableTest, MetadataRetentionMustBeFiniteAndPositive)
{
    EXPECT_NO_THROW(JobTable{JobTableOptions{}});
    auto options = Options();
    options.failureRetention = 0ms;
    EXPECT_THROW(JobTable{options}, std::invalid_argument);
    options.failureRetention = std::chrono::hours(24 * 366);
    EXPECT_THROW(JobTable{options}, std::invalid_argument);
    options = Options();
    options.tombstoneRetention = 0ms;
    EXPECT_THROW(JobTable{options}, std::invalid_argument);
}
TEST(JobTableTest, PublishingRetainsDeadlineAndLateSuccessCannotCommit)
{
    JobTable table(Options());
    const JobTimePoint now{};
    ASSERT_TRUE(table.CreatePendingJob("a", WithDeadline(test::MakeJobInvocation(), now + 5ms), now));
    ASSERT_TRUE(table.BeginCompletion("a", DeliveredEvidence()));
    EXPECT_FALSE(Complete(table, "a", DeliveredResult(), now + 5ms));
    EXPECT_EQ(Sweep(table, now + 5ms).timedOutJobs, 1U);
    EXPECT_EQ(Find(table, "a", now + 5ms).State(), JobState::kTimedOut);
}
}  // namespace
}  // namespace dcp
