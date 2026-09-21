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

TEST(JobTableTest, RejectsInvalidTransitionsAndDuplicateCompletion)
{
    const auto now = JobTimePoint{};
    JobTable table;
    EXPECT_FALSE(table.MarkRunning("missing", now));
    EXPECT_FALSE(table.CreatePendingJob("", "model/7", now));
    ASSERT_TRUE(table.CreatePendingJob("job", "model/7", now));
    ASSERT_TRUE(table.MarkRunning("job", now));
    EXPECT_FALSE(table.MarkRunning("job", now));
    EXPECT_FALSE(table.FailPendingJob("job", "拒绝覆盖运行态", now));
    ASSERT_TRUE(table.CompleteJob("job", ExecutionOutcome::Succeeded("{}"), now));
    EXPECT_FALSE(table.CompleteJob("job", ExecutionOutcome::Failed(ExecutionCode::kInternal, "重复完成"), now));
    EXPECT_EQ(JobState::kSucceeded, table.FindJob("job")->state);
    EXPECT_EQ(2U, table.TotalResultBytes());
}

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

    now += std::chrono::milliseconds(10);
    EXPECT_EQ(0U, registry.CleanupTerminalJobs(now));
    now += std::chrono::milliseconds(1);
    EXPECT_EQ(1U, registry.CleanupTerminalJobs(now));
    EXPECT_EQ(1U, registry.JobCount());
    EXPECT_EQ(1U, registry.CleanupTerminalJobs(now));
    EXPECT_EQ(0U, registry.JobCount());
}

TEST(JobTableTest, TerminalCountNeverExceedsHardCapUnderFlood)
{
    // 完成速度远高于清扫吞吐时数量仍不得突破 maxTerminalJobs。
    // 全程不调 CleanupTerminalJobs，证明约束在**准入点**成立而不是依赖后台清扫
    auto now = JobTimePoint{};
    JobTableOptions options;
    options.maxTerminalJobs = 2;
    options.cleanupBatchSize = 1;
    JobTable registry(options);

    for (int index = 0; index < 100; ++index) {
        const std::string jobId = "job-" + std::to_string(index);
        ASSERT_TRUE(registry.CreatePendingJob(jobId, "model/7", now));
        ASSERT_TRUE(
            registry.CompleteJob(jobId, ExecutionOutcome::Failed(ExecutionCode::kExecutionFailed, "失败"), now));
        EXPECT_LE(registry.JobCount(), options.maxTerminalJobs) << "第 " << index << " 个终态作业后数量越界";
        now += std::chrono::milliseconds(1);
    }

    EXPECT_EQ(2U, registry.JobCount());
    // 淘汰的是最旧的终态，保留最新两条
    EXPECT_TRUE(registry.FindJob("job-99").has_value());
    EXPECT_TRUE(registry.FindJob("job-98").has_value());
    EXPECT_FALSE(registry.FindJob("job-0").has_value());
}

TEST(JobTableTest, OversizedErrorMessageIsTruncatedAndAccounted)
{
    auto now = JobTimePoint{};
    JobTableOptions options;
    options.maxTotalResultBytes = 1024;
    options.maxErrorMessageBytes = 128;
    JobTable registry(options);

    // 错误返回并不天然“小”：4096 字节错误文本不得豁免预算
    const std::string hugeError(4096, 'e');
    ASSERT_TRUE(registry.CreatePendingJob("job-a", "model/7", now));
    ASSERT_TRUE(
        registry.CompleteJob("job-a", ExecutionOutcome::Failed(ExecutionCode::kExecutionFailed, hugeError), now));

    const auto record = registry.FindJob("job-a");
    ASSERT_TRUE(record.has_value());
    EXPECT_EQ(JobState::kFailed, record->state);
    EXPECT_LE(record->errorMessage.size(), options.maxErrorMessageBytes);
    // 固定后缀使调用方能识别文案已被截断
    EXPECT_NE(std::string::npos, record->errorMessage.find("...[truncated]"));
    EXPECT_EQ(record->errorMessage.size(), registry.TotalErrorBytes());
    // 错误文本计入独立预算，不污染结果字节计数
    EXPECT_EQ(0U, registry.TotalResultBytes());
}

TEST(JobTableTest, ImpossibleNewResultDoesNotEvictOld)
{
    // 单结果上限 > 总预算属不一致选项（YAML 入口已拒绝），此处刻意直接构造以验证
    // 降级行为：不可能装入的新结果不得先淘汰旧的成功结果
    auto now = JobTimePoint{};
    JobTableOptions options;
    options.maxResultBytesPerJob = 32;
    options.maxTotalResultBytes = 16;
    JobTable registry(options);

    ASSERT_TRUE(registry.CreatePendingJob("old", "model/7", now));
    ASSERT_TRUE(registry.CompleteJob("old", ExecutionOutcome::Succeeded("12345678"), now));
    ASSERT_EQ(8U, registry.TotalResultBytes());

    now += std::chrono::milliseconds(1);
    ASSERT_TRUE(registry.CreatePendingJob("new", "model/7", now));
    ASSERT_TRUE(registry.CompleteJob("new", ExecutionOutcome::Succeeded(std::string(20, 'x')), now));

    // 新作业失败，但旧作业及其结果完好无损（修复前会先删旧再失败，两头落空）
    const auto newRecord = registry.FindJob("new");
    ASSERT_TRUE(newRecord.has_value());
    EXPECT_EQ(JobState::kFailed, newRecord->state);
    const auto oldRecord = registry.FindJob("old");
    ASSERT_TRUE(oldRecord.has_value());
    EXPECT_EQ(JobState::kSucceeded, oldRecord->state);
    EXPECT_EQ("12345678", oldRecord->resultJson);
    EXPECT_EQ(8U, registry.TotalResultBytes());
}

TEST(JobTableTest, RepeatedCompletionDoesNotDoubleCount)
{
    auto now = JobTimePoint{};
    JobTable registry;

    ASSERT_TRUE(registry.CreatePendingJob("job-a", "model/7", now));
    ASSERT_TRUE(registry.CompleteJob("job-a", ExecutionOutcome::Failed(ExecutionCode::kTimeout, "超时"), now));
    const std::size_t errorBytesAfterFirst = registry.TotalErrorBytes();
    const std::size_t jobCountAfterFirst = registry.JobCount();
    EXPECT_GT(errorBytesAfterFirst, 0U);

    // 已终态：重复完成被拒，错误预算与数量均不变，文案不被覆盖
    EXPECT_FALSE(registry.CompleteJob("job-a", ExecutionOutcome::Failed(ExecutionCode::kInternal, "内部错误"), now));
    EXPECT_FALSE(registry.CompleteJob("job-a", ExecutionOutcome::Succeeded("{}"), now));
    EXPECT_EQ(errorBytesAfterFirst, registry.TotalErrorBytes());
    EXPECT_EQ(jobCountAfterFirst, registry.JobCount());
    EXPECT_EQ("超时", registry.FindJob("job-a")->errorMessage);
    EXPECT_EQ(0U, registry.TotalResultBytes());
}

TEST(JobTableTest, CleanupAndEvictionKeepErrorBudgetBalanced)
{
    auto now = JobTimePoint{};
    JobTableOptions options;
    options.maxTerminalJobs = 3;
    options.maxResultBytesPerJob = 32;
    options.maxTotalResultBytes = 64;
    options.maxErrorMessageBytes = 32;
    JobTable registry(options);

    // 计数平衡不变量：两个计数器均等于存活记录对应字段的实际长度之和
    const auto expectBalanced = [&registry]() {
        std::size_t actualErrorBytes = 0;
        std::size_t actualResultBytes = 0;
        for (int index = 0; index < 6; ++index) {
            const auto record = registry.FindJob("job-" + std::to_string(index));
            if (record.has_value()) {
                actualErrorBytes += record->errorMessage.size();
                actualResultBytes += record->resultJson.size();
            }
        }
        EXPECT_EQ(actualErrorBytes, registry.TotalErrorBytes());
        EXPECT_EQ(actualResultBytes, registry.TotalResultBytes());
    };

    // 交替提交成功与失败作业，同时触发准入点数量淘汰与结果字节预算回收
    for (int index = 0; index < 6; ++index) {
        const std::string jobId = "job-" + std::to_string(index);
        ASSERT_TRUE(registry.CreatePendingJob(jobId, "model/7", now));
        const auto outcome = index % 2 == 0
                                 ? ExecutionOutcome::Succeeded(std::string(24, 'r'))
                                 : ExecutionOutcome::Failed(ExecutionCode::kExecutionFailed, std::string(48, 'e'));
        ASSERT_TRUE(registry.CompleteJob(jobId, outcome, now));
        expectBalanced();
        EXPECT_LE(registry.JobCount(), options.maxTerminalJobs);
        now += std::chrono::milliseconds(1);
    }

    // TTL 清扫清空全部记录后，两个计数均归零
    EXPECT_GT(registry.CleanupTerminalJobs(now + std::chrono::hours(2)), 0U);
    EXPECT_EQ(0U, registry.JobCount());
    expectBalanced();
    EXPECT_EQ(0U, registry.TotalErrorBytes());
    EXPECT_EQ(0U, registry.TotalResultBytes());
}

TEST(JobTableTest, PendingAndRunningCarryNoTerminalCode)
{
    auto now = JobTimePoint{};
    JobTable table;
    ASSERT_TRUE(table.CreatePendingJob("job-a", "model/7", now));
    EXPECT_FALSE(table.FindJob("job-a")->executionCode.has_value());

    ASSERT_TRUE(table.MarkRunning("job-a", now));
    const auto running = table.FindJob("job-a");
    ASSERT_TRUE(running.has_value());
    EXPECT_EQ(JobState::kRunning, running->state);
    // Running 不得携带伪终态结果
    EXPECT_FALSE(running->executionCode.has_value());
}

TEST(JobTableTest, TerminalRecordRetainsExecutionCode)
{
    auto now = JobTimePoint{};
    JobTable table;
    ASSERT_TRUE(table.CreatePendingJob("ok", "model/7", now));
    ASSERT_TRUE(table.CompleteJob("ok", ExecutionOutcome::Succeeded("{}"), now));
    const auto succeeded = table.FindJob("ok");
    ASSERT_TRUE(succeeded.has_value());
    ASSERT_TRUE(succeeded->executionCode.has_value());
    EXPECT_EQ(ExecutionCode::kSucceeded, *succeeded->executionCode);

    ASSERT_TRUE(table.CreatePendingJob("bad", "model/7", now));
    ASSERT_TRUE(table.CompleteJob("bad", ExecutionOutcome::Failed(ExecutionCode::kNotFound, "无可用 Worker"), now));
    const auto failed = table.FindJob("bad");
    ASSERT_TRUE(failed.has_value());
    ASSERT_TRUE(failed->executionCode.has_value());
    EXPECT_EQ(ExecutionCode::kNotFound, *failed->executionCode);
}

TEST(JobTableTest, TimeoutAndInternalAreDistinguishable)
{
    // 审查报告附录 A 的 outcome_loss 观察转正式回归：两个作业以不同执行码完成、
    // 错误字符串完全相同，保留下来的字段必须能区分它们
    auto now = JobTimePoint{};
    JobTable table;
    const std::string sameMessage = "计算失败";
    ASSERT_TRUE(table.CreatePendingJob("timeout", "model/7", now));
    ASSERT_TRUE(table.CompleteJob("timeout", ExecutionOutcome::Failed(ExecutionCode::kTimeout, sameMessage), now));
    ASSERT_TRUE(table.CreatePendingJob("internal", "model/7", now));
    ASSERT_TRUE(table.CompleteJob("internal", ExecutionOutcome::Failed(ExecutionCode::kInternal, sameMessage), now));

    const auto timeoutRecord = table.FindJob("timeout");
    const auto internalRecord = table.FindJob("internal");
    ASSERT_TRUE(timeoutRecord.has_value());
    ASSERT_TRUE(internalRecord.has_value());
    // 文案完全相同，仅凭 errorMessage 无法区分；机器可读码必须不同
    EXPECT_EQ(timeoutRecord->errorMessage, internalRecord->errorMessage);
    ASSERT_TRUE(timeoutRecord->executionCode.has_value());
    ASSERT_TRUE(internalRecord->executionCode.has_value());
    EXPECT_EQ(ExecutionCode::kTimeout, *timeoutRecord->executionCode);
    EXPECT_EQ(ExecutionCode::kInternal, *internalRecord->executionCode);
}

TEST(JobTableTest, DispatchFailureAndStorageLimitCarryDistinctCodes)
{
    auto now = JobTimePoint{};
    JobTable table;
    // 派发失败：任务从未开始执行，归为 kUnavailable（可重试）
    ASSERT_TRUE(table.CreatePendingJob("dispatch", "model/7", now));
    ASSERT_TRUE(table.FailPendingJob("dispatch", "Master 正在停止", now));
    const auto dispatchRecord = table.FindJob("dispatch");
    ASSERT_TRUE(dispatchRecord.has_value());
    ASSERT_TRUE(dispatchRecord->executionCode.has_value());
    EXPECT_EQ(ExecutionCode::kUnavailable, *dispatchRecord->executionCode);

    // 结果超存储限制：算法已成功但 Master 无法保留，归为 kInternal 而不是算法失败
    JobTableOptions options;
    options.maxResultBytesPerJob = 4;
    JobTable limited(options);
    ASSERT_TRUE(limited.CreatePendingJob("oversized", "model/7", now));
    ASSERT_TRUE(limited.CompleteJob("oversized", ExecutionOutcome::Succeeded("12345"), now));
    const auto oversizedRecord = limited.FindJob("oversized");
    ASSERT_TRUE(oversizedRecord.has_value());
    EXPECT_EQ(JobState::kFailed, oversizedRecord->state);
    ASSERT_TRUE(oversizedRecord->executionCode.has_value());
    EXPECT_EQ(ExecutionCode::kInternal, *oversizedRecord->executionCode);
}

}  // namespace
}  // namespace dcp
