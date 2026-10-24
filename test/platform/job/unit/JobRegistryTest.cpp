#include <atomic>
#include <chrono>
#include <cstdint>
#include <future>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include <gtest/gtest.h>

#include "infra/memory/MemoryBudget.h"
#include "job/JobRegistry.h"
#include "support/JobTestSupport.h"

namespace dcp {
namespace {
using namespace std::chrono_literals;
using execution_contract::ExecutionCode;
TaskOutcome MakeTaskResult(std::string bytes = "result")
{
    const auto invocation = test::MakeJobInvocation();
    return TaskOutcome::Succeeded(
        PayloadEncoding::kProtobuf, payload::Payload(std::move(bytes)), {},
        {invocation.selected.selection.release, invocation.selected.selection.operation,
         "00000000-0000-4000-8000-000000000001"}
    );
}
class JobRegistryTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_options.memoryBudget = m_memoryBudget;
        m_options.failureRetention = 10ms;
        m_options.tombstoneRetention = 10ms;
        m_options.maxAdmittedJobs = 2;
        m_options.clockNow = [this] { return JobTimePoint{} + std::chrono::milliseconds(m_elapsed.load()); };
        m_jobs = std::make_unique<JobRegistry>(m_options);
    }
    bool Create(const std::string& id, std::size_t maxBytes = 32, JobTimePoint deadline = JobTimePoint{} + 1s)
    {
        auto prepared = test::MakeJobInvocation("input", maxBytes);
        prepared.deadline = deadline;
        return !m_jobs->CreatePendingJob(id, prepared);
    }
    JobRecord Find(const std::string& id)
    {
        auto record = m_jobs->FindJob(id);
        if (!record) {
            throw std::runtime_error("Job 测试记录不存在");
        }
        return *record;
    }
    payload::PayloadReceiver ReceiveResult(const std::string& id, std::string_view bytes)
    {
        auto begun = m_jobs->ReceiveResult(id, PayloadEncoding::kProtobuf, bytes.size());
        if (const auto* failure = std::get_if<storage::FileFailure>(&begun)) {
            throw std::runtime_error("结果接收失败：" + failure->message);
        }
        auto receiver = std::get<payload::PayloadReceiver>(std::move(begun));
        for (std::size_t offset = 0; offset < bytes.size(); offset += payload::kChunkBytes) {
            if (const auto failure = receiver.Write(bytes.substr(offset, payload::kChunkBytes))) {
                throw std::runtime_error("结果写入失败：" + failure->message);
            }
        }
        return receiver;
    }
    TaskOutcome FinishResult(payload::PayloadReceiver& receiver)
    {
        auto finished = receiver.Finish();
        if (const auto* failure = std::get_if<storage::FileFailure>(&finished)) {
            return TaskOutcome::Failed(ExecutionCode::kExecutionFailed, failure->message);
        }
        auto reference = MakeTaskResult("");
        const auto& success = std::get<TaskSuccess>(reference.value);
        return TaskOutcome::Succeeded(
            success.resultEncoding, std::get<payload::Payload>(std::move(finished)), {}, success.receipt
        );
    }
    std::atomic<std::int64_t> m_elapsed{0};
    std::shared_ptr<memory::MemoryBudget> m_memoryBudget = std::make_shared<memory::MemoryBudget>(8 * 1024 * 1024);
    JobRegistryOptions m_options;
    std::unique_ptr<JobRegistry> m_jobs;
};

TEST_F(JobRegistryTest, StartupRequiresTheProcessMemoryBudget)
{
    auto options = m_options;
    options.memoryBudget.reset();
    EXPECT_THROW(JobRegistry{options}, std::invalid_argument);
}
TEST_F(JobRegistryTest, AdmissionOnlyReservesMetadataAndRejectsDuplicateOrFullAdmission)
{
    ASSERT_TRUE(Create("a"));
    ASSERT_TRUE(Create("b"));
    EXPECT_FALSE(Create("a"));
    EXPECT_FALSE(Create("full"));
    EXPECT_EQ(m_jobs->JobCount(), 2U);
    EXPECT_EQ(m_memoryBudget->Snapshot().usedBytes, 0U);
    EXPECT_EQ(m_jobs->ResultSnapshot().entries, 0U);
    EXPECT_TRUE(m_jobs->RemovePendingJob("b"));
    EXPECT_TRUE(Create("replacement"));
    EXPECT_FALSE(Create("expired", 32, JobTimePoint{}));
}
TEST_F(JobRegistryTest, CompleteBodyAndOriginalBudgetMoveToTheConsumerExactlyOnce)
{
    const std::string bytes(256, 'b');
    ASSERT_TRUE(Create("a", bytes.size()));
    ASSERT_TRUE(m_jobs->MarkRunning("a"));
    auto receiver = ReceiveResult("a", bytes);
    auto outcome = FinishResult(receiver);
    auto& body = std::get<TaskSuccess>(outcome.value).result;
    ASSERT_TRUE(body.IsMemory());
    const auto* originalBuffer = body.MemoryBytes().data();
    const auto charged = m_memoryBudget->Snapshot().usedBytes;
    const auto peak = m_memoryBudget->Snapshot().peakBytes;
    EXPECT_GE(charged, bytes.size() + 1);
    ASSERT_TRUE(m_jobs->CompleteTask("a", std::move(outcome)));
    EXPECT_EQ(Find("a").State(), JobState::kSucceeded);
    EXPECT_EQ(Find("a").Result()->receipt, std::get<TaskSuccess>(MakeTaskResult().value).receipt);
    EXPECT_EQ(m_jobs->ResultSnapshot().size, bytes.size());
    EXPECT_EQ(m_jobs->ResultSnapshot().entries, 1U);
    auto result = m_jobs->AcquireResult("a");
    ASSERT_TRUE(std::holds_alternative<payload::Payload>(result));
    auto& delivered = std::get<payload::Payload>(result);
    EXPECT_EQ(delivered.MemoryBytes(), bytes);
    EXPECT_EQ(delivered.MemoryBytes().data(), originalBuffer);
    EXPECT_EQ(m_jobs->ResultSnapshot().entries, 0U);
    EXPECT_EQ(m_memoryBudget->Snapshot().usedBytes, charged);
    EXPECT_EQ(m_memoryBudget->Snapshot().peakBytes, peak);
    EXPECT_EQ(std::get<JobResultFailure>(m_jobs->AcquireResult("a")).code, JobResultCode::kNotReady);
    m_elapsed = 10;
    EXPECT_EQ(m_jobs->CleanupTerminalJobs().removedRecords, 1U);
    EXPECT_EQ(m_memoryBudget->Snapshot().usedBytes, charged);
    EXPECT_EQ(delivered.MemoryBytes(), bytes);
    delivered.Release();
    EXPECT_EQ(m_memoryBudget->Snapshot().usedBytes, 0U);
}
TEST_F(JobRegistryTest, CompletionWaitSeesSuccessOnlyAfterTheWholeResultFinishes)
{
    ASSERT_TRUE(Create("a"));
    ASSERT_TRUE(m_jobs->MarkRunning("a"));
    auto begun = m_jobs->ReceiveResult("a", PayloadEncoding::kProtobuf, 4);
    ASSERT_TRUE(std::holds_alternative<payload::PayloadReceiver>(begun));
    auto receiver = std::get<payload::PayloadReceiver>(std::move(begun));
    ASSERT_FALSE(receiver.Write("da"));
    std::promise<void> checked;
    std::atomic<bool> firstCheck{true};
    auto waiting = std::async(std::launch::async, [&] {
        return m_jobs->WaitForCompletion("a", JobTimePoint::clock::now() + 2s, [&] {
            if (firstCheck.exchange(false)) {
                checked.set_value();
            }
            return false;
        });
    });
    checked.get_future().wait();
    EXPECT_EQ(waiting.wait_for(0ms), std::future_status::timeout);
    EXPECT_EQ(Find("a").State(), JobState::kRunning);
    EXPECT_EQ(m_jobs->ResultSnapshot().entries, 0U);
    EXPECT_EQ(std::get<JobResultFailure>(m_jobs->AcquireResult("a")).code, JobResultCode::kNotReady);
    ASSERT_FALSE(receiver.Write("ta"));
    ASSERT_TRUE(m_jobs->CompleteTask("a", FinishResult(receiver)));
    ASSERT_EQ(waiting.wait_for(500ms), std::future_status::ready);
    EXPECT_EQ(std::get<JobRecord>(waiting.get()).State(), JobState::kSucceeded);
    auto result = m_jobs->AcquireResult("a");
    ASSERT_TRUE(std::holds_alternative<payload::Payload>(result));
    EXPECT_EQ(std::get<payload::Payload>(result).MemoryBytes(), "data");
}
TEST_F(JobRegistryTest, ShortAndOversizedReceptionNeverPublishPartialSuccess)
{
    for (const auto* id : {"short", "oversized"}) {
        ASSERT_TRUE(Create(id));
        ASSERT_TRUE(m_jobs->MarkRunning(id));
        auto begun = m_jobs->ReceiveResult(id, PayloadEncoding::kProtobuf, 4);
        ASSERT_TRUE(std::holds_alternative<payload::PayloadReceiver>(begun));
        auto receiver = std::get<payload::PayloadReceiver>(std::move(begun));
        if (std::string_view(id) == "short") {
            ASSERT_FALSE(receiver.Write("da"));
        } else {
            ASSERT_TRUE(receiver.Write("extra"));
        }
        auto finished = receiver.Finish();
        ASSERT_TRUE(std::holds_alternative<storage::FileFailure>(finished));
        EXPECT_EQ(m_jobs->ResultSnapshot().entries, 0U);
        EXPECT_EQ(Find(id).State(), JobState::kRunning);
        ASSERT_TRUE(m_jobs->CompleteTask(id, TaskOutcome::Failed(ExecutionCode::kInternal, "结果长度不完整")));
        EXPECT_EQ(Find(id).State(), JobState::kFailed);
        EXPECT_EQ(m_memoryBudget->Snapshot().usedBytes, 0U);
    }
}
TEST_F(JobRegistryTest, RootReceiverRejectsWrongEncodingLengthAndDuplicateWriter)
{
    ASSERT_TRUE(Create("a"));
    ASSERT_TRUE(m_jobs->MarkRunning("a"));
    auto wrong = m_jobs->ReceiveResult("a", PayloadEncoding::kJson, 4);
    ASSERT_TRUE(std::holds_alternative<storage::FileFailure>(wrong));
    EXPECT_EQ(std::get<storage::FileFailure>(wrong).code, storage::FileCode::kInvalidArgument);
    auto oversized = m_jobs->ReceiveResult("a", PayloadEncoding::kProtobuf, 33);
    EXPECT_TRUE(std::holds_alternative<storage::FileFailure>(oversized));
    EXPECT_EQ(m_memoryBudget->Snapshot().usedBytes, 0U);
    auto receiver = ReceiveResult("a", "data");
    auto duplicate = m_jobs->ReceiveResult("a", PayloadEncoding::kProtobuf, 4);
    ASSERT_TRUE(std::holds_alternative<storage::FileFailure>(duplicate));
    EXPECT_EQ(std::get<storage::FileFailure>(duplicate).code, storage::FileCode::kDuplicate);
    EXPECT_TRUE(m_jobs->CompleteTask("a", FinishResult(receiver)));
}
TEST_F(JobRegistryTest, InsufficientBudgetRejectsReceptionBeforeAnyResultAllocation)
{
    ASSERT_TRUE(Create("a"));
    ASSERT_TRUE(m_jobs->MarkRunning("a"));
    auto occupied = m_memoryBudget->TryAcquire(m_memoryBudget->Limit());
    ASSERT_TRUE(occupied);
    auto received = m_jobs->ReceiveResult("a", PayloadEncoding::kProtobuf, 4);
    ASSERT_TRUE(std::holds_alternative<storage::FileFailure>(received));
    EXPECT_EQ(std::get<storage::FileFailure>(received).code, storage::FileCode::kCapacity);
    EXPECT_EQ(m_jobs->ResultSnapshot().entries, 0U);
    EXPECT_EQ(m_memoryBudget->Snapshot().usedBytes, m_memoryBudget->Limit());
    EXPECT_TRUE(m_jobs->CompleteTask("a", TaskOutcome::Failed(ExecutionCode::kUnavailable, "接收预算不足")));
    EXPECT_EQ(Find("a").State(), JobState::kFailed);
    occupied.reset();
    EXPECT_EQ(m_memoryBudget->Snapshot().usedBytes, 0U);
}
TEST_F(JobRegistryTest, UnbudgetedNativeResultCannotBypassTheProcessLimit)
{
    ASSERT_TRUE(Create("a"));
    auto occupied = m_memoryBudget->TryAcquire(m_memoryBudget->Limit());
    ASSERT_TRUE(occupied);
    ASSERT_TRUE(m_jobs->CompleteTask("a", MakeTaskResult()));
    const auto record = Find("a");
    EXPECT_EQ(record.State(), JobState::kFailed);
    ASSERT_TRUE(record.Failure());
    EXPECT_EQ(record.Failure()->execution.code, ExecutionCode::kUnavailable);
    EXPECT_EQ(record.Failure()->execution.fact, execution_contract::ExecutionFact::kUnspecified);
    EXPECT_EQ(m_jobs->ResultSnapshot().entries, 0U);
    EXPECT_EQ(m_memoryBudget->Snapshot().usedBytes, m_memoryBudget->Limit());
}
TEST_F(JobRegistryTest, ForeignResultBudgetCannotBePublishedAsOwnedProcessMemory)
{
    ASSERT_TRUE(Create("a"));
    memory::MemoryBudget foreign(128);
    auto lease = foreign.TryAcquire(32);
    ASSERT_TRUE(lease);
    auto outcome = MakeTaskResult("data");
    std::get<TaskSuccess>(outcome.value).result = payload::Payload("data", std::move(*lease));
    ASSERT_TRUE(m_jobs->CompleteTask("a", std::move(outcome)));
    const auto record = Find("a");
    ASSERT_TRUE(record.Failure());
    EXPECT_EQ(record.Failure()->execution.code, ExecutionCode::kInternal);
    EXPECT_EQ(record.Failure()->execution.fact, execution_contract::ExecutionFact::kUnspecified);
    EXPECT_EQ(m_memoryBudget->Snapshot().usedBytes, 0U);
    EXPECT_EQ(foreign.Snapshot().usedBytes, 0U);
}
TEST_F(JobRegistryTest, WrongEncodingReceiptAndOversizedSuccessBecomeFailures)
{
    for (int mutation = 0; mutation < 5; ++mutation) {
        const auto id = std::to_string(mutation);
        ASSERT_TRUE(Create(id, 4));
        auto outcome = MakeTaskResult("data");
        auto& success = std::get<TaskSuccess>(outcome.value);
        if (mutation == 0) {
            success.resultEncoding = PayloadEncoding::kJson;
        } else if (mutation == 1) {
            success.receipt.pluginInstanceId.clear();
        } else if (mutation == 2) {
            success.receipt.operation = "other";
        } else if (mutation == 3) {
            success.receipt.target.version = "other";
        } else {
            success.result = payload::Payload("extra");
        }
        ASSERT_TRUE(m_jobs->CompleteTask(id, std::move(outcome)));
        EXPECT_EQ(Find(id).State(), JobState::kFailed);
        EXPECT_EQ(m_jobs->ResultSnapshot().entries, 0U);
        EXPECT_EQ(m_memoryBudget->Snapshot().usedBytes, 0U);
        m_elapsed.fetch_add(10);
        m_jobs->CleanupTerminalJobs();
    }
}
TEST_F(JobRegistryTest, CancelledReceiverRetainsItsBudgetUntilTheActualReceptionTailExits)
{
    ASSERT_TRUE(Create("a"));
    ASSERT_TRUE(m_jobs->MarkRunning("a"));
    auto receiver = ReceiveResult("a", "data");
    const auto charged = m_memoryBudget->Snapshot().usedBytes;
    ASSERT_GT(charged, 0U);
    ASSERT_TRUE(m_jobs->CancelJob("a"));
    EXPECT_EQ(Find("a").State(), JobState::kCancelled);
    EXPECT_EQ(m_memoryBudget->Snapshot().usedBytes, charged);
    EXPECT_FALSE(m_jobs->CompleteTask("a", FinishResult(receiver)));
    EXPECT_EQ(m_memoryBudget->Snapshot().usedBytes, 0U);
    EXPECT_EQ(m_jobs->ResultSnapshot().entries, 0U);
}
TEST_F(JobRegistryTest, RunningTimeoutRejectsLateSuccessWithoutPrematurelyReleasingItsBody)
{
    ASSERT_TRUE(Create("a", 32, JobTimePoint{} + 1ms));
    ASSERT_TRUE(m_jobs->MarkRunning("a"));
    auto receiver = ReceiveResult("a", "result");
    auto outcome = FinishResult(receiver);
    const auto charged = m_memoryBudget->Snapshot().usedBytes;
    m_elapsed = 1;
    EXPECT_EQ(m_jobs->CleanupTerminalJobs().timedOutJobs, 1U);
    EXPECT_TRUE(Find("a").ExecutionMayContinue());
    EXPECT_EQ(m_memoryBudget->Snapshot().usedBytes, charged);
    EXPECT_FALSE(m_jobs->CompleteTask("a", std::move(outcome)));
    EXPECT_EQ(Find("a").State(), JobState::kTimedOut);
    EXPECT_EQ(m_memoryBudget->Snapshot().usedBytes, 0U);
}
TEST_F(JobRegistryTest, CompletionRechecksDeadlineAfterTheReceiverHasFinished)
{
    ASSERT_TRUE(Create("a", 32, JobTimePoint{} + 5ms));
    ASSERT_TRUE(m_jobs->MarkRunning("a"));
    auto receiver = ReceiveResult("a", "data");
    auto outcome = FinishResult(receiver);
    m_elapsed = 5;
    ASSERT_TRUE(m_jobs->CompleteTask("a", std::move(outcome)));
    EXPECT_EQ(Find("a").State(), JobState::kTimedOut);
    EXPECT_EQ(Find("a").Failure()->execution.code, ExecutionCode::kTimeout);
    EXPECT_EQ(Find("a").Failure()->execution.fact, execution_contract::ExecutionFact::kUnspecified);
    EXPECT_EQ(m_memoryBudget->Snapshot().usedBytes, 0U);
}
TEST_F(JobRegistryTest, ConcurrentDuplicateCompletionsPublishOnlyOneOwnedResult)
{
    ASSERT_TRUE(Create("a"));
    ASSERT_TRUE(m_jobs->MarkRunning("a"));
    std::promise<void> start;
    auto ready = start.get_future().share();
    auto complete = [&](std::string bytes) {
        ready.wait();
        return m_jobs->CompleteTask("a", MakeTaskResult(std::move(bytes)));
    };
    auto first = std::async(std::launch::async, complete, "first");
    auto second = std::async(std::launch::async, complete, "second");
    start.set_value();
    const bool firstCommitted = first.get();
    const bool secondCommitted = second.get();
    EXPECT_NE(firstCommitted, secondCommitted);
    EXPECT_EQ(m_jobs->ResultSnapshot().entries, 1U);
    auto result = m_jobs->AcquireResult("a");
    ASSERT_TRUE(std::holds_alternative<payload::Payload>(result));
    const auto& bytes = std::get<payload::Payload>(result).MemoryBytes();
    EXPECT_TRUE(bytes == "first" || bytes == "second");
    std::get<payload::Payload>(result).Release();
    EXPECT_EQ(m_memoryBudget->Snapshot().usedBytes, 0U);
}
TEST_F(JobRegistryTest, OldGenerationCannotReceiveOrPublishIntoAReusedJobId)
{
    ASSERT_TRUE(Create("same"));
    ASSERT_TRUE(m_jobs->MarkRunning("same"));
    const auto oldToken = Find("same").resultToken;
    auto oldReceiver = ReceiveResult("same", "old");
    auto oldOutcome = FinishResult(oldReceiver);
    ASSERT_TRUE(m_jobs->CancelJob("same"));
    m_elapsed = 10;
    ASSERT_EQ(m_jobs->CleanupTerminalJobs().removedRecords, 1U);
    ASSERT_TRUE(Create("same"));
    ASSERT_TRUE(m_jobs->MarkRunning("same"));
    const auto newToken = Find("same").resultToken;
    EXPECT_NE(oldToken, newToken);
    auto late = m_jobs->ReceiveResult("same", PayloadEncoding::kProtobuf, 3, oldToken);
    EXPECT_TRUE(std::holds_alternative<storage::FileFailure>(late));
    EXPECT_FALSE(m_jobs->CompleteTask("same", std::move(oldOutcome), oldToken));
    EXPECT_EQ(Find("same").State(), JobState::kRunning);
    auto receiver = ReceiveResult("same", "new");
    ASSERT_TRUE(m_jobs->CompleteTask("same", FinishResult(receiver), newToken));
    auto result = m_jobs->AcquireResult("same");
    ASSERT_TRUE(std::holds_alternative<payload::Payload>(result));
    EXPECT_EQ(std::get<payload::Payload>(result).MemoryBytes(), "new");
}
TEST_F(JobRegistryTest, OldGenerationCannotCancelWaitForOrReleaseAReplacementStillReceiving)
{
    ASSERT_TRUE(Create("same"));
    const auto oldToken = Find("same").resultToken;
    ASSERT_TRUE(m_jobs->CancelJob("same", ExecutionCode::kCancelled, oldToken));
    m_elapsed = 10;
    ASSERT_EQ(m_jobs->CleanupTerminalJobs().removedRecords, 1U);
    ASSERT_TRUE(Create("same"));
    ASSERT_TRUE(m_jobs->MarkRunning("same"));
    const auto newToken = Find("same").resultToken;
    EXPECT_NE(oldToken, newToken);
    EXPECT_FALSE(m_jobs->CancelJob("same", ExecutionCode::kCancelled, oldToken));
    auto oldWait = m_jobs->WaitForCompletion("same", JobTimePoint::clock::now() + 1s, {}, oldToken);
    ASSERT_TRUE(std::holds_alternative<JobWaitFailure>(oldWait));
    EXPECT_EQ(std::get<JobWaitFailure>(oldWait).code, JobWaitCode::kNotFound);
    m_jobs->ReleaseResult("same", oldToken);
    EXPECT_EQ(Find("same").State(), JobState::kRunning);
    auto receiver = ReceiveResult("same", "new");
    ASSERT_TRUE(m_jobs->CompleteTask("same", FinishResult(receiver), newToken));
    auto newWait = m_jobs->WaitForCompletion("same", JobTimePoint::clock::now() + 1s, {}, newToken);
    ASSERT_TRUE(std::holds_alternative<JobRecord>(newWait));
    EXPECT_EQ(std::get<JobRecord>(newWait).State(), JobState::kSucceeded);
    auto result = m_jobs->AcquireResult("same", newToken);
    ASSERT_TRUE(std::holds_alternative<payload::Payload>(result));
    EXPECT_EQ(std::get<payload::Payload>(result).MemoryBytes(), "new");
}
TEST_F(JobRegistryTest, OldGenerationCannotAcquireOrReleaseTheReplacementCompleteResult)
{
    ASSERT_TRUE(Create("same"));
    const auto oldToken = Find("same").resultToken;
    ASSERT_TRUE(m_jobs->CancelJob("same", ExecutionCode::kCancelled, oldToken));
    m_elapsed = 10;
    ASSERT_EQ(m_jobs->CleanupTerminalJobs().removedRecords, 1U);
    ASSERT_TRUE(Create("same"));
    const auto newToken = Find("same").resultToken;
    ASSERT_TRUE(m_jobs->CompleteTask("same", MakeTaskResult("new"), newToken));
    const auto charged = m_memoryBudget->Snapshot().usedBytes;
    auto stale = m_jobs->AcquireResult("same", oldToken);
    ASSERT_TRUE(std::holds_alternative<JobResultFailure>(stale));
    EXPECT_EQ(std::get<JobResultFailure>(stale).code, JobResultCode::kNotFound);
    auto oldWait = m_jobs->WaitForCompletion("same", JobTimePoint::clock::now() + 1s, {}, oldToken);
    ASSERT_TRUE(std::holds_alternative<JobWaitFailure>(oldWait));
    EXPECT_EQ(std::get<JobWaitFailure>(oldWait).code, JobWaitCode::kNotFound);
    m_jobs->ReleaseResult("same", oldToken);
    EXPECT_EQ(m_jobs->ResultSnapshot().entries, 1U);
    EXPECT_EQ(m_jobs->ResultSnapshot().size, 3U);
    EXPECT_EQ(m_memoryBudget->Snapshot().usedBytes, charged);
    auto result = m_jobs->AcquireResult("same", newToken);
    ASSERT_TRUE(std::holds_alternative<payload::Payload>(result));
    auto& body = std::get<payload::Payload>(result);
    EXPECT_EQ(body.MemoryBytes(), "new");
    EXPECT_EQ(m_memoryBudget->Snapshot().usedBytes, charged);
    body.Release();
    EXPECT_EQ(m_memoryBudget->Snapshot().usedBytes, 0U);
}
TEST_F(JobRegistryTest, TerminalCleanupReleasesOnlyTheUnclaimedResult)
{
    ASSERT_TRUE(Create("a"));
    ASSERT_TRUE(m_jobs->CompleteTask("a", MakeTaskResult()));
    EXPECT_GT(m_memoryBudget->Snapshot().usedBytes, 0U);
    m_elapsed = 10;
    EXPECT_EQ(m_jobs->CleanupTerminalJobs().removedRecords, 1U);
    EXPECT_EQ(m_jobs->ResultSnapshot().entries, 0U);
    EXPECT_EQ(m_memoryBudget->Snapshot().usedBytes, 0U);
    EXPECT_EQ(std::get<JobResultFailure>(m_jobs->AcquireResult("a")).code, JobResultCode::kNotFound);
}
TEST_F(JobRegistryTest, AbandonedSynchronousConsumerReleasesTheCompleteResultImmediately)
{
    ASSERT_TRUE(Create("a"));
    ASSERT_TRUE(m_jobs->CompleteTask("a", MakeTaskResult()));
    EXPECT_EQ(m_jobs->ResultSnapshot().entries, 1U);
    m_jobs->ReleaseResult("a");
    EXPECT_EQ(m_jobs->ResultSnapshot().entries, 0U);
    EXPECT_EQ(m_memoryBudget->Snapshot().usedBytes, 0U);
    EXPECT_EQ(Find("a").State(), JobState::kSucceeded);
    EXPECT_EQ(std::get<JobResultFailure>(m_jobs->AcquireResult("a")).code, JobResultCode::kNotReady);
}
TEST_F(JobRegistryTest, EmptyBinaryAndMultiChunkResultsAreDeliveredWithoutFileFallback)
{
    const std::vector<std::string> bodies{
        "",
        std::string(
            "\0\xff"
            "data",
            6
        ),
        std::string(payload::kChunkBytes + 17, 'm')
    };
    for (std::size_t index = 0; index < bodies.size(); ++index) {
        const auto id = std::to_string(index);
        ASSERT_TRUE(Create(id, bodies[index].size()));
        ASSERT_TRUE(m_jobs->MarkRunning(id));
        auto receiver = ReceiveResult(id, bodies[index]);
        ASSERT_TRUE(m_jobs->CompleteTask(id, FinishResult(receiver)));
        auto result = m_jobs->AcquireResult(id);
        ASSERT_TRUE(std::holds_alternative<payload::Payload>(result));
        auto& body = std::get<payload::Payload>(result);
        EXPECT_TRUE(body.IsMemory());
        EXPECT_EQ(body.MemoryBytes(), bodies[index]);
        body.Release();
        EXPECT_EQ(m_memoryBudget->Snapshot().usedBytes, 0U);
        m_elapsed.fetch_add(10);
        m_jobs->CleanupTerminalJobs();
    }
}
TEST_F(JobRegistryTest, CompletionWaitDistinguishesMissingDeadlineAndReentrantInterruption)
{
    auto missing = m_jobs->WaitForCompletion("missing", JobTimePoint::clock::now() + 1s, {});
    ASSERT_TRUE(std::holds_alternative<JobWaitFailure>(missing));
    EXPECT_EQ(std::get<JobWaitFailure>(missing).code, JobWaitCode::kNotFound);
    ASSERT_TRUE(Create("a"));
    auto timedOut = m_jobs->WaitForCompletion("a", JobTimePoint::clock::now() + 20ms, {});
    ASSERT_TRUE(std::holds_alternative<JobWaitFailure>(timedOut));
    EXPECT_EQ(std::get<JobWaitFailure>(timedOut).code, JobWaitCode::kTimedOut);
    EXPECT_EQ(Find("a").State(), JobState::kPending);
    auto interrupted = m_jobs->WaitForCompletion("a", JobTimePoint::clock::now() + 1s, [&] {
        EXPECT_EQ(Find("a").State(), JobState::kPending);
        return true;
    });
    ASSERT_TRUE(std::holds_alternative<JobWaitFailure>(interrupted));
    EXPECT_EQ(std::get<JobWaitFailure>(interrupted).code, JobWaitCode::kInterrupted);
    EXPECT_EQ(Find("a").State(), JobState::kPending);
    auto failedCheck = m_jobs->WaitForCompletion("a", JobTimePoint::clock::now() + 1s, []() -> bool {
        throw std::runtime_error("中断检查失败");
    });
    ASSERT_TRUE(std::holds_alternative<JobWaitFailure>(failedCheck));
    EXPECT_EQ(std::get<JobWaitFailure>(failedCheck).code, JobWaitCode::kInterrupted);
}

TEST_F(JobRegistryTest, CompletionWaitChecksInterruptionWithoutWaitingForJobDeadline)
{
    ASSERT_TRUE(Create("a"));
    std::promise<void> checked;
    std::atomic<bool> firstCheck{true};
    std::atomic<bool> stopRequested{false};
    auto waiting = std::async(std::launch::async, [&] {
        return m_jobs->WaitForCompletion("a", JobTimePoint::clock::now() + 2s, [&] {
            const bool stopped = stopRequested.load();
            if (firstCheck.exchange(false)) {
                checked.set_value();
            }
            return stopped;
        });
    });
    checked.get_future().wait();
    stopRequested.store(true);
    ASSERT_EQ(waiting.wait_for(500ms), std::future_status::ready);
    const auto result = waiting.get();
    ASSERT_TRUE(std::holds_alternative<JobWaitFailure>(result));
    EXPECT_EQ(std::get<JobWaitFailure>(result).code, JobWaitCode::kInterrupted);
}

TEST_F(JobRegistryTest, CompletionWaitReturnsExistingTerminalBeforeExpiredWaitDeadline)
{
    ASSERT_TRUE(Create("a"));
    ASSERT_TRUE(m_jobs->MarkRunning("a"));
    auto receiver = ReceiveResult("a", "data");
    ASSERT_TRUE(m_jobs->CompleteTask("a", FinishResult(receiver)));
    const auto result = m_jobs->WaitForCompletion("a", JobTimePoint::clock::now() - 1s, [] { return true; });
    ASSERT_TRUE(std::holds_alternative<JobRecord>(result));
    EXPECT_EQ(std::get<JobRecord>(result).State(), JobState::kSucceeded);
}

TEST_F(JobRegistryTest, CompletionWaitObservesCancellationFailureRemovalAndSweepTimeout)
{
    for (int mutation = 0; mutation < 5; ++mutation) {
        const auto jobId = std::to_string(mutation);
        const auto businessDeadline = JobTimePoint{} + std::chrono::milliseconds(m_elapsed.load()) + 1s;
        ASSERT_TRUE(Create(jobId, 32, businessDeadline));
        std::promise<void> checked;
        std::atomic<bool> firstCheck{true};
        auto waiting = std::async(std::launch::async, [&] {
            return m_jobs->WaitForCompletion(jobId, JobTimePoint::clock::now() + 2s, [&] {
                if (firstCheck.exchange(false)) {
                    checked.set_value();
                }
                return false;
            });
        });
        checked.get_future().wait();
        JobState expected = JobState::kFailed;
        if (mutation == 0) {
            EXPECT_TRUE(m_jobs->CancelJob(jobId));
            expected = JobState::kCancelled;
        } else if (mutation == 1) {
            EXPECT_TRUE(m_jobs->FailPendingJob(jobId));
        } else if (mutation == 2) {
            EXPECT_TRUE(m_jobs->RemovePendingJob(jobId));
        } else if (mutation == 3) {
            EXPECT_TRUE(
                m_jobs->CompleteTask(jobId, TaskOutcome::Failed(execution_contract::ExecutionCode::kInternal, "失败"))
            );
        } else {
            m_elapsed.fetch_add(1000);
            EXPECT_EQ(m_jobs->CleanupTerminalJobs().timedOutJobs, 1U);
            expected = JobState::kTimedOut;
        }
        ASSERT_EQ(waiting.wait_for(500ms), std::future_status::ready);
        const auto result = waiting.get();
        if (mutation == 2) {
            ASSERT_TRUE(std::holds_alternative<JobWaitFailure>(result));
            EXPECT_EQ(std::get<JobWaitFailure>(result).code, JobWaitCode::kNotFound);
        } else {
            ASSERT_TRUE(std::holds_alternative<JobRecord>(result));
            EXPECT_EQ(std::get<JobRecord>(result).State(), expected);
        }
        m_elapsed.fetch_add(100);
        m_jobs->CleanupTerminalJobs();
    }
}

TEST_F(JobRegistryTest, ExplicitTerminationReasonsKeepTimeoutAndShutdownFacts)
{
    using execution_contract::ExecutionCode;
    int index = 0;
    for (const auto reason : {ExecutionCode::kCancelled, ExecutionCode::kTimeout, ExecutionCode::kStopping}) {
        const auto jobId = std::to_string(index++);
        const auto businessDeadline = JobTimePoint{} + std::chrono::milliseconds(m_elapsed.load()) + 1s;
        ASSERT_TRUE(Create(jobId, 32, businessDeadline));
        ASSERT_TRUE(m_jobs->MarkRunning(jobId));
        ASSERT_TRUE(m_jobs->CancelJob(jobId, reason));
        auto expectedState = JobState::kCancelled;
        if (reason == ExecutionCode::kTimeout) {
            expectedState = JobState::kTimedOut;
        } else if (reason == ExecutionCode::kStopping) {
            expectedState = JobState::kFailed;
        }
        const auto result = m_jobs->WaitForCompletion(jobId, JobTimePoint::clock::now() + 1s, {});
        ASSERT_TRUE(std::holds_alternative<JobRecord>(result));
        const auto& record = std::get<JobRecord>(result);
        EXPECT_EQ(record.State(), expectedState);
        EXPECT_EQ(record.Failure()->execution.code, reason);
        EXPECT_EQ(record.Failure()->execution.fact, execution_contract::ExecutionFact::kMayContinue);
        EXPECT_TRUE(record.ExecutionMayContinue());
        EXPECT_FALSE(m_jobs->CancelJob(jobId));
        EXPECT_EQ(Find(jobId).Failure()->execution.code, reason);
        EXPECT_EQ(m_memoryBudget->Snapshot().usedBytes, 0U);
        m_elapsed.fetch_add(100);
        m_jobs->CleanupTerminalJobs();
    }
    ASSERT_TRUE(Create("invalid", 32, JobTimePoint{} + 1s));
    EXPECT_FALSE(m_jobs->CancelJob("invalid", ExecutionCode::kInternal));
    EXPECT_EQ(Find("invalid").State(), JobState::kPending);
}

}  // namespace
}  // namespace dcp
