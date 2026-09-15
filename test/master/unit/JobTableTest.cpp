/**
 * @file JobTableTest.cpp
 * @brief Master 异步 Job 本地状态测试
 */

#include <chrono>
#include <string>

#include <gtest/gtest.h>

#include "Job/JobTable.h"

namespace dcp {
namespace {

using execution_contract::ExecutionCode;
using execution_contract::ExecutionOutcome;

TEST(JobTableTest, CreatesTransitionsAndCompletesJob)
{
    auto now = JobTimePoint{};
    JobTable registry;
    ASSERT_TRUE(registry.CreatePendingJob("job-a", "model/7", now));
    EXPECT_FALSE(registry.CreatePendingJob("job-a", "model/7", now));
    ASSERT_TRUE(registry.MarkRunning("job-a", now));
    ASSERT_TRUE(registry.CompleteJob("job-a", ExecutionOutcome::Succeeded(R"({"ok":true})"), now));

    const auto record = registry.FindJob("job-a");
    ASSERT_TRUE(record.has_value());
    EXPECT_EQ(JobState::kSucceeded, record->state);
    EXPECT_EQ(100U, record->progressPercent);
    EXPECT_EQ(R"({"ok":true})", record->resultJson);
    EXPECT_TRUE(record->finishedAt.has_value());
}

TEST(JobTableTest, RemovesOnlyPendingJob)
{
    auto now = JobTimePoint{};
    JobTable registry;
    ASSERT_TRUE(registry.CreatePendingJob("pending", "model/7", now));
    EXPECT_TRUE(registry.RemovePendingJob("pending"));
    EXPECT_FALSE(registry.FindJob("pending").has_value());

    ASSERT_TRUE(registry.CreatePendingJob("running", "model/7", now));
    ASSERT_TRUE(registry.MarkRunning("running", now));
    EXPECT_FALSE(registry.RemovePendingJob("running"));
}

TEST(JobTableTest, DispatchFailureOnlyChangesPendingJob)
{
    auto now = JobTimePoint{};
    JobTable registry;
    ASSERT_TRUE(registry.CreatePendingJob("job-a", "model/7", now));
    ASSERT_TRUE(registry.FailPendingJob("job-a", "队列停止", now));
    const auto record = registry.FindJob("job-a");
    ASSERT_TRUE(record.has_value());
    EXPECT_EQ(JobState::kFailed, record->state);
    EXPECT_EQ("队列停止", record->errorMessage);
    EXPECT_FALSE(registry.FailPendingJob("job-a", "重复失败", now));
}

TEST(JobTableTest, OversizedResultBecomesFailure)
{
    auto now = JobTimePoint{};
    JobTableOptions options;
    options.maxResultBytesPerJob = 4;
    JobTable registry(options);
    ASSERT_TRUE(registry.CreatePendingJob("job-a", "model/7", now));
    ASSERT_TRUE(registry.MarkRunning("job-a", now));
    ASSERT_TRUE(registry.CompleteJob("job-a", ExecutionOutcome::Succeeded("12345"), now));

    const auto record = registry.FindJob("job-a");
    ASSERT_TRUE(record.has_value());
    EXPECT_EQ(JobState::kFailed, record->state);
    EXPECT_TRUE(record->resultJson.empty());
}

TEST(JobTableTest, TotalResultBudgetReclaimsOldestTerminalJob)
{
    auto now = JobTimePoint{};
    JobTableOptions options;
    options.maxResultBytesPerJob = 8;
    options.maxTotalResultBytes = 5;
    JobTable registry(options);

    ASSERT_TRUE(registry.CreatePendingJob("old", "model/7", now));
    ASSERT_TRUE(registry.CompleteJob("old", ExecutionOutcome::Succeeded("123"), now));
    now += std::chrono::milliseconds(1);
    ASSERT_TRUE(registry.CreatePendingJob("new", "model/7", now));
    ASSERT_TRUE(registry.CompleteJob("new", ExecutionOutcome::Succeeded("456"), now));

    EXPECT_FALSE(registry.FindJob("old").has_value());
    EXPECT_TRUE(registry.FindJob("new").has_value());
    EXPECT_EQ(3U, registry.TotalResultBytes());
}

TEST(JobTableTest, CleanupUsesRetentionAndBatchLimit)
{
    auto now = JobTimePoint{};
    JobTableOptions options;
    options.terminalRetention = std::chrono::milliseconds(10);
    options.cleanupBatchSize = 1;
    JobTable registry(options);
    ASSERT_TRUE(registry.CreatePendingJob("job-a", "model/7", now));
    ASSERT_TRUE(registry.CompleteJob("job-a", ExecutionOutcome::Failed(ExecutionCode::kExecutionFailed, "失败"), now));
    ASSERT_TRUE(registry.CreatePendingJob("job-b", "model/7", now));
    ASSERT_TRUE(registry.CompleteJob("job-b", ExecutionOutcome::Failed(ExecutionCode::kExecutionFailed, "失败"), now));

    now += std::chrono::milliseconds(11);
    EXPECT_EQ(1U, registry.CleanupTerminalJobs(now));
    EXPECT_EQ(1U, registry.JobCount());
    EXPECT_EQ(1U, registry.CleanupTerminalJobs(now));
    EXPECT_EQ(0U, registry.JobCount());
}

}  // namespace
}  // namespace dcp
