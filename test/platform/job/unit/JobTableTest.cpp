#include <chrono>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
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
JobFailure FailedResult(ExecutionFact fact = ExecutionFact::kUnspecified)
{
    return {
        execution_contract::ExecutionFailure::Create(ExecutionCode::kExecutionFailed, {}, std::nullopt, fact),
        "算法失败"
    };
}
JobTableOptions Options()
{
    JobTableOptions options;
    options.failureRetention = 10ms;
    options.tombstoneRetention = 10ms;
    options.maxAdmittedJobs = 2;
    return options;
}
JobRecord Find(const JobTable& table, const std::string& id)
{
    auto record = table.FindJob(id);
    if (!record) {
        throw std::runtime_error("Job 测试记录不存在");
    }
    return *record;
}
TEST(JobTableTest, PendingAndRunningSubmitCompleteSuccessWithoutAnIntermediateState)
{
    const JobTimePoint now{};
    for (const bool running : {false, true}) {
        JobTable table(Options());
        ASSERT_TRUE(table.CreatePendingJob("a", WithDeadline(test::MakeJobInvocation(), now + 1s), now));
        if (running) {
            ASSERT_TRUE(table.MarkRunning("a", now));
        }
        const auto unfinished = Find(table, "a");
        EXPECT_FALSE(unfinished.Result());
        EXPECT_FALSE(unfinished.Failure());
        ASSERT_TRUE(table.CompleteJob("a", DeliveredResult(), now));
        const auto completed = Find(table, "a");
        EXPECT_EQ(completed.State(), JobState::kSucceeded);
        ASSERT_TRUE(completed.Result());
        EXPECT_EQ(completed.Result()->encoding, kOutput);
        EXPECT_EQ(completed.Result()->size, 6U);
        EXPECT_EQ(completed.Result()->receipt, DeliveredResult().receipt);
        EXPECT_FALSE(completed.Failure());
    }
}
TEST(JobTableTest, CompletionPreservesTheReportedExecutionFactInEitherAdmittedState)
{
    const JobTimePoint now{};
    for (const bool running : {false, true}) {
        for (const auto fact : {ExecutionFact::kMayContinue, ExecutionFact::kNotStarted, ExecutionFact::kUnspecified}) {
            JobTable table(Options());
            ASSERT_TRUE(table.CreatePendingJob("a", WithDeadline(test::MakeJobInvocation(), now + 1s), now));
            if (running) {
                ASSERT_TRUE(table.MarkRunning("a", now));
            }
            auto failed = FailedResult(fact);
            ASSERT_TRUE(table.CompleteJob("a", std::move(failed), now));
            const auto record = Find(table, "a");
            ASSERT_TRUE(record.Failure());
            EXPECT_EQ(record.Failure()->execution.fact, fact);
            EXPECT_EQ(record.Failure()->message, "算法失败");
            EXPECT_EQ(record.Failure()->execution.code, ExecutionCode::kExecutionFailed);
            EXPECT_FALSE(table.CancelJob("a", now));
            EXPECT_FALSE(table.CompleteJob("a", DeliveredResult(), now));
            EXPECT_EQ(Find(table, "a").Failure()->execution.fact, fact);
        }
    }
}
TEST(JobTableTest, CancellationReasonsDeriveExecutionFactOnlyFromPendingOrRunning)
{
    const JobTimePoint now{};
    for (const bool running : {false, true}) {
        for (const auto reason : {ExecutionCode::kCancelled, ExecutionCode::kTimeout, ExecutionCode::kStopping}) {
            JobTable table(Options());
            ASSERT_TRUE(table.CreatePendingJob("a", WithDeadline(test::MakeJobInvocation(), now + 1s), now));
            if (running) {
                ASSERT_TRUE(table.MarkRunning("a", now));
            }
            ASSERT_TRUE(table.CancelJob("a", now, reason));
            const auto record = Find(table, "a");
            ASSERT_TRUE(record.Failure());
            const auto expectedFact = running ? ExecutionFact::kMayContinue : ExecutionFact::kNotStarted;
            EXPECT_EQ(record.Failure()->execution.fact, expectedFact);
            EXPECT_EQ(record.Failure()->execution.code, reason);
            EXPECT_FALSE(record.Result());
            EXPECT_FALSE(table.CompleteJob("a", FailedResult(), now));
        }
    }
}
TEST(JobTableTest, PendingShutdownKeepsItsReasonAndDoesNotPretendExecutionStarted)
{
    JobTable table(Options());
    const JobTimePoint now{};
    ASSERT_TRUE(table.CreatePendingJob("queued", WithDeadline(test::MakeJobInvocation(), now + 1s), now));
    ASSERT_TRUE(table.FailPendingJob("queued", now));
    const auto record = Find(table, "queued");
    EXPECT_EQ(record.State(), JobState::kFailed);
    ASSERT_TRUE(record.Failure());
    EXPECT_EQ(record.Failure()->execution.code, ExecutionCode::kStopping);
    EXPECT_EQ(record.Failure()->execution.fact, ExecutionFact::kNotStarted);
    EXPECT_FALSE(record.Result());
    EXPECT_FALSE(table.CompleteJob("queued", DeliveredResult(), now));
    ASSERT_TRUE(table.CreatePendingJob("running", WithDeadline(test::MakeJobInvocation(), now + 1s), now));
    ASSERT_TRUE(table.MarkRunning("running", now));
    EXPECT_FALSE(table.FailPendingJob("running", now));
    EXPECT_EQ(Find(table, "running").State(), JobState::kRunning);
}
TEST(JobTableTest, CompletedSuccessCannotBeOverwrittenByCancellationOrTheOldExecutionDeadline)
{
    const JobTimePoint now{};
    JobTable table(Options());
    ASSERT_TRUE(table.CreatePendingJob("a", WithDeadline(test::MakeJobInvocation(), now + 1ms), now));
    ASSERT_TRUE(table.MarkRunning("a", now));
    ASSERT_TRUE(table.CompleteJob("a", DeliveredResult(), now));
    for (const auto reason : {ExecutionCode::kCancelled, ExecutionCode::kTimeout, ExecutionCode::kStopping}) {
        EXPECT_FALSE(table.CancelJob("a", now, reason));
    }
    EXPECT_EQ(table.Sweep(now + 1ms).timedOutJobs, 0U);
    EXPECT_EQ(Find(table, "a").State(), JobState::kSucceeded);
}
TEST(JobTableTest, AdmissionReservesMetadataAndNeverEvictsRetainedRecords)
{
    JobTable table(Options());
    const JobTimePoint now{};
    ASSERT_TRUE(table.CreatePendingJob("a", WithDeadline(test::MakeJobInvocation(), now + 1s), now));
    ASSERT_TRUE(table.CompleteJob("a", DeliveredResult(), now));
    ASSERT_TRUE(table.CreatePendingJob("b", WithDeadline(test::MakeJobInvocation(), now + 1s), now));
    EXPECT_FALSE(table.CreatePendingJob("c", WithDeadline(test::MakeJobInvocation(), now + 1s), now));
    EXPECT_EQ(Find(table, "a").State(), JobState::kSucceeded);
    EXPECT_TRUE(table.RemovePendingJob("b"));
    EXPECT_TRUE(table.CreatePendingJob("c", WithDeadline(test::MakeJobInvocation(), now + 1s), now));
}
TEST(JobTableTest, FirstTerminalCompletionWinsAndRejectsDuplicateOrMissingCallbacks)
{
    JobTable table(Options());
    const JobTimePoint now{};
    EXPECT_FALSE(table.CompleteJob("missing", DeliveredResult(), now));
    ASSERT_TRUE(table.CreatePendingJob("failed", WithDeadline(test::MakeJobInvocation(), now + 1s), now));
    ASSERT_TRUE(table.CompleteJob("failed", FailedResult(), now));
    EXPECT_FALSE(table.CompleteJob("failed", DeliveredResult(), now));
    EXPECT_FALSE(table.CompleteJob("failed", FailedResult(), now));
    EXPECT_FALSE(table.MarkRunning("failed", now));
    EXPECT_EQ(Find(table, "failed").Failure()->message, "算法失败");
    ASSERT_TRUE(table.CreatePendingJob("success", WithDeadline(test::MakeJobInvocation(), now + 1s), now));
    ASSERT_TRUE(table.MarkRunning("success", now));
    ASSERT_TRUE(table.CompleteJob("success", DeliveredResult(), now));
    EXPECT_FALSE(table.CompleteJob("success", FailedResult(), now));
    EXPECT_FALSE(table.CompleteJob("success", DeliveredResult(), now));
    EXPECT_EQ(Find(table, "success").State(), JobState::kSucceeded);
}
TEST(JobTableTest, MatchesJobChecksTheGenerationWithoutCopyingObservationState)
{
    JobTable table(Options());
    const JobTimePoint now{};
    const std::string id = "same";
    static_assert(noexcept(table.MatchesJob(id, {})), "代次退出核对应为无抛操作");
    EXPECT_FALSE(table.MatchesJob(id, {}));
    EXPECT_FALSE(table.MatchesJob(id, "old"));
    ASSERT_TRUE(table.CreatePendingJob(id, WithDeadline(test::MakeJobInvocation(), now + 1s), now, "old"));
    EXPECT_TRUE(table.MatchesJob(id, {}));
    EXPECT_TRUE(table.MatchesJob(id, "old"));
    EXPECT_FALSE(table.MatchesJob(id, "other"));
    ASSERT_TRUE(table.CancelJob(id, now));
    EXPECT_TRUE(table.MatchesJob(id, "old"));
    ASSERT_EQ(table.Sweep(now + 10ms).removedRecords, 1U);
    EXPECT_FALSE(table.MatchesJob(id, "old"));
    ASSERT_TRUE(table.CreatePendingJob(id, WithDeadline(test::MakeJobInvocation(), now + 1s), now + 10ms, "new"));
    EXPECT_TRUE(table.MatchesJob(id, {}));
    EXPECT_FALSE(table.MatchesJob(id, "old"));
    EXPECT_TRUE(table.MatchesJob(id, "new"));
}
TEST(JobTableTest, LateCompletionCannotCommitToAReusedJobIdWithAnotherGenerationToken)
{
    JobTable table(Options());
    const JobTimePoint now{};
    ASSERT_TRUE(table.CreatePendingJob("same", WithDeadline(test::MakeJobInvocation(), now + 1s), now, "old"));
    ASSERT_TRUE(table.CancelJob("same", now));
    ASSERT_EQ(table.Sweep(now + 10ms).removedRecords, 1U);
    ASSERT_TRUE(table.CreatePendingJob("same", WithDeadline(test::MakeJobInvocation(), now + 1s), now + 10ms, "new"));
    ASSERT_TRUE(table.MarkRunning("same", now + 10ms));
    EXPECT_FALSE(table.CompleteJob("same", DeliveredResult(), now + 10ms, "old"));
    EXPECT_FALSE(table.CompleteJob("same", FailedResult(), now + 10ms, "old"));
    EXPECT_EQ(Find(table, "same").State(), JobState::kRunning);
    EXPECT_TRUE(table.CompleteJob("same", DeliveredResult(), now + 10ms, "new"));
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
    EXPECT_FALSE(Find(table, "queued").ExecutionMayContinue());
    EXPECT_EQ(Find(table, "queued").Failure()->execution.fact, ExecutionFact::kNotStarted);
    EXPECT_TRUE(Find(table, "running").ExecutionMayContinue());
    EXPECT_FALSE(table.CompleteJob("running", DeliveredResult(), now + 2ms));
}
TEST(JobTableTest, SuccessfulMetadataEndsAtTheTombstoneDeadlineAndReleasesItsGeneration)
{
    auto options = Options();
    options.tombstoneRetention = 20ms;
    JobTable table(options);
    const JobTimePoint now{};
    ASSERT_TRUE(table.CreatePendingJob("a", WithDeadline(test::MakeJobInvocation(), now + 1s), now, "generation"));
    ASSERT_TRUE(table.CompleteJob("a", DeliveredResult(), now));
    EXPECT_TRUE(table.Sweep(now + 19ms).releaseResults.empty());
    EXPECT_EQ(Find(table, "a").State(), JobState::kSucceeded);
    const auto change = table.Sweep(now + 20ms);
    EXPECT_EQ(change.removedRecords, 1U);
    ASSERT_EQ(change.releaseResults.size(), 1U);
    EXPECT_EQ(change.releaseResults.front(), "a");
    ASSERT_EQ(change.releaseTokens.size(), 1U);
    EXPECT_EQ(change.releaseTokens.front().first, "a");
    EXPECT_EQ(change.releaseTokens.front().second, "generation");
    EXPECT_FALSE(table.FindJob("a"));
    EXPECT_TRUE(table.Sweep(now + 30ms).releaseResults.empty());
}
TEST(JobTableTest, SuccessAndFailureMetadataUseTheirOwnRetentionFromTerminalCommit)
{
    auto options = Options();
    options.tombstoneRetention = 20ms;
    JobTable table(options);
    const JobTimePoint acceptedAt{};
    for (const auto* id : {"success", "failure"}) {
        ASSERT_TRUE(table.CreatePendingJob(id, WithDeadline(test::MakeJobInvocation(), acceptedAt + 1s), acceptedAt, id)
        );
        ASSERT_TRUE(table.MarkRunning(id, acceptedAt));
    }
    const auto committedAt = acceptedAt + 5ms;
    ASSERT_TRUE(table.CompleteJob("success", DeliveredResult(), committedAt));
    ASSERT_TRUE(table.CompleteJob("failure", FailedResult(), committedAt));
    EXPECT_EQ(table.Sweep(committedAt + 9ms).removedRecords, 0U);
    const auto failures = table.Sweep(committedAt + 10ms);
    EXPECT_EQ(failures.removedRecords, 1U);
    ASSERT_EQ(failures.releaseResults.size(), 1U);
    EXPECT_EQ(failures.releaseResults.front(), "failure");
    ASSERT_EQ(failures.releaseTokens.size(), 1U);
    EXPECT_EQ(failures.releaseTokens.front().second, "failure");
    EXPECT_FALSE(table.FindJob("failure"));
    EXPECT_EQ(Find(table, "success").State(), JobState::kSucceeded);
    EXPECT_EQ(table.Sweep(committedAt + 19ms).removedRecords, 0U);
    const auto successes = table.Sweep(committedAt + 20ms);
    EXPECT_EQ(successes.removedRecords, 1U);
    ASSERT_EQ(successes.releaseResults.size(), 1U);
    EXPECT_EQ(successes.releaseResults.front(), "success");
    ASSERT_EQ(successes.releaseTokens.size(), 1U);
    EXPECT_EQ(successes.releaseTokens.front().second, "success");
    EXPECT_FALSE(table.FindJob("success"));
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
        ASSERT_TRUE(table.CompleteJob(id, failed, now));
    }
    const auto record = Find(table, "a");
    ASSERT_TRUE(record.Failure());
    EXPECT_EQ(record.Failure()->message, "lon");
    EXPECT_EQ(record.Failure()->execution.diagnostics, "diag");
    EXPECT_EQ(record.Failure()->execution.externalCode, 17);
    EXPECT_EQ(table.Sweep(now + 10ms).removedRecords, 1U);
    EXPECT_EQ(table.JobCount(), 1U);
    EXPECT_EQ(table.Sweep(now + 10ms).removedRecords, 1U);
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
TEST(JobTableTest, LateSuccessAtTheExecutionDeadlineCannotCommit)
{
    JobTable table(Options());
    const JobTimePoint now{};
    ASSERT_TRUE(table.CreatePendingJob("a", WithDeadline(test::MakeJobInvocation(), now + 5ms), now));
    EXPECT_FALSE(table.CompleteJob("a", DeliveredResult(), now + 5ms));
    EXPECT_EQ(table.Sweep(now + 5ms).timedOutJobs, 1U);
    EXPECT_EQ(Find(table, "a").State(), JobState::kTimedOut);
}
}  // namespace
}  // namespace dcp
