#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <filesystem>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <variant>
#include <vector>

#include <gtest/gtest.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

#include "infra/identity/Uuid.h"
#include "job/JobRegistry.h"
#include "support/JobTestSupport.h"

namespace {
enum class SlowOperation
{
    kNone,
    kStat,
    kUnlink,
    kSync,
    kClock
};
struct StorageGate
{
    std::atomic<SlowOperation> operation{SlowOperation::kNone};
    std::mutex mutex;
    std::condition_variable condition;
    bool blocked = false;
    bool released = false;
    void Arm(SlowOperation value)
    {
        std::lock_guard<std::mutex> lock(mutex);
        blocked = false;
        released = false;
        operation.store(value);
    }
    void Block(SlowOperation value)
    {
        if (!operation.compare_exchange_strong(value, SlowOperation::kNone)) {
            return;
        }
        std::unique_lock<std::mutex> lock(mutex);
        blocked = true;
        condition.notify_all();
        condition.wait(lock, [this] { return released; });
    }
    bool Wait()
    {
        std::unique_lock<std::mutex> lock(mutex);
        return condition.wait_for(lock, std::chrono::seconds(2), [this] { return blocked; });
    }
    void Release()
    {
        std::lock_guard<std::mutex> lock(mutex);
        released = true;
        operation.store(SlowOperation::kNone);
        condition.notify_all();
    }
} storageGate;
}  // namespace
extern "C" int __real_fstatvfs(int, struct statvfs*);
extern "C" int __wrap_fstatvfs(int descriptor, struct statvfs* status)
{
    storageGate.Block(SlowOperation::kStat);
    return __real_fstatvfs(descriptor, status);
}
extern "C" int __real_unlinkat(int, const char*, int);
extern "C" int __wrap_unlinkat(int descriptor, const char* name, int flags)
{
    storageGate.Block(SlowOperation::kUnlink);
    return __real_unlinkat(descriptor, name, flags);
}
extern "C" int __real_fsync(int);
extern "C" int __wrap_fsync(int descriptor)
{
    storageGate.Block(SlowOperation::kSync);
    return __real_fsync(descriptor);
}

namespace dcp {
namespace {
using namespace std::chrono_literals;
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
        m_directory = std::filesystem::temp_directory_path() / ("dcp-job-registry-" + GenerateUuidV4());
        JobResultStoreOptions storeOptions;
        storeOptions.directory = m_directory;
        storeOptions.maxTotalSize = 64;
        storeOptions.maxFileSize = 32;
        storeOptions.minFreeSize = 0;
        storeOptions.utcNow = [this] {
            return storage::FileTimePoint(std::chrono::seconds(1700000000)) +
                   std::chrono::milliseconds(m_elapsed.load());
        };
        m_storeOptions = storeOptions;
        m_store = std::make_unique<JobResultStore>(storeOptions);
        m_options.resultRetention = 20ms;
        m_options.failureRetention = 10ms;
        m_options.tombstoneRetention = 10ms;
        m_options.maxAdmittedJobs = 2;
        m_options.clockNow = [this] { return JobTimePoint{} + std::chrono::milliseconds(m_elapsed.load()); };
        m_jobs = std::make_unique<JobRegistry>(m_options, *m_store);
    }
    void TearDown() override
    {
        chmod(m_directory.c_str(), 0700);
        m_jobs.reset();
        m_store.reset();
        std::filesystem::remove_all(m_directory);
    }
    bool Create(const std::string& id, std::size_t budget = 32, JobTimePoint deadline = JobTimePoint{} + 1s)
    {
        auto prepared = test::MakeJobInvocation("input", budget);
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
        if (const auto* failure = std::get_if<ResultStoreFailure>(&begun)) {
            throw std::runtime_error("预留结果接收失败：" + failure->message);
        }
        auto receiver = std::get<payload::PayloadReceiver>(std::move(begun));
        if (const auto failure = receiver.Write(bytes)) {
            throw std::runtime_error("预留结果写入失败：" + failure->message);
        }
        return receiver;
    }
    TaskOutcome FinishResult(const std::string& id, payload::PayloadReceiver& receiver)
    {
        auto finished = receiver.Finish();
        if (const auto* failure = std::get_if<storage::FileFailure>(&finished)) {
            return TaskOutcome::Failed(execution_contract::ExecutionCode::kExecutionFailed, failure->message);
        }
        auto body = std::get<payload::Payload>(std::move(finished));
        EXPECT_TRUE(body.PublishedToken(*m_store, id).has_value());
        auto reference = MakeTaskResult("");
        const auto& success = std::get<TaskSuccess>(reference.value);
        return TaskOutcome::Succeeded(success.resultEncoding, std::move(body), {}, success.receipt);
    }
    std::string Read(JobResultLease& lease)
    {
        std::string bytes(lease.Size(), '\0');
        std::string error;
        std::size_t count = 0;
        EXPECT_TRUE(lease.Read(0, bytes.data(), bytes.size(), count, error)) << error;
        EXPECT_EQ(count, bytes.size());
        return bytes;
    }
    void EnablePersistence()
    {
        m_jobs.reset();
        m_store.reset();
        m_storeOptions.retentionMode = storage::FileRetentionMode::kPersistent;
        m_store = std::make_unique<JobResultStore>(m_storeOptions);
        m_jobs = std::make_unique<JobRegistry>(m_options, *m_store);
    }
    std::atomic<std::int64_t> m_elapsed{0};
    std::filesystem::path m_directory;
    JobRegistryOptions m_options;
    JobResultStoreOptions m_storeOptions;
    std::unique_ptr<JobResultStore> m_store;
    std::unique_ptr<JobRegistry> m_jobs;
};

TEST_F(JobRegistryTest, StartupResultRetentionMustBeExplicitFiniteAndPositive)
{
    auto options = m_options;
    options.resultRetention = 0ms;
    EXPECT_THROW((JobRegistry{options, *m_store}), std::invalid_argument);
    options.resultRetention = std::chrono::hours(24 * 366);
    EXPECT_THROW((JobRegistry{options, *m_store}), std::invalid_argument);
}

TEST_F(JobRegistryTest, RestartRestoresResultRetentionAndCapacityWithoutRestoringAnyJob)
{
    EnablePersistence();
    ASSERT_TRUE(Create("retained"));
    ASSERT_TRUE(m_jobs->MarkRunning("retained"));
    ASSERT_TRUE(m_jobs->CompleteTask("retained", MakeTaskResult()));
    const auto expiry = Find("retained").Result()->expiresAtUtc;
    m_jobs.reset();
    m_store.reset();
    m_elapsed = 10;
    m_store = std::make_unique<JobResultStore>(m_storeOptions);
    m_jobs = std::make_unique<JobRegistry>(m_options, *m_store);
    EXPECT_EQ(m_jobs->JobCount(), 0U);
    EXPECT_EQ(m_store->UsedSize(), 6U);
    const auto restoredRetention = m_store->Retention("retained");
    if (!restoredRetention.has_value()) {
        FAIL() << "重启后结果缺少已持久提交的原始到期时间";
    }
    EXPECT_EQ(restoredRetention.value().expiresAtUtc, expiry);
    const auto missingJob = m_jobs->AcquireResult("retained");
    ASSERT_TRUE(std::holds_alternative<JobResultFailure>(missingJob));
    EXPECT_EQ(std::get<JobResultFailure>(missingJob).code, JobResultCode::kNotFound);
    m_elapsed = 20;
    m_jobs->CleanupTerminalJobs();
    EXPECT_EQ(m_store->UsedSize(), 0U);
    EXPECT_EQ(m_store->EntryCount(), 0U);
}

TEST_F(JobRegistryTest, IndexCommitFailureCannotPublishJobSuccessForACompleteCandidate)
{
    EnablePersistence();
    ASSERT_TRUE(Create("candidate"));
    ASSERT_TRUE(m_jobs->MarkRunning("candidate"));
    auto receiver = ReceiveResult("candidate", "result");
    auto outcome = FinishResult("candidate", receiver);
    ASSERT_EQ(chmod(m_directory.c_str(), 0500), 0);
    const bool completed = m_jobs->CompleteTask("candidate", std::move(outcome));
    ASSERT_EQ(chmod(m_directory.c_str(), 0700), 0);
    EXPECT_TRUE(completed);
    const auto record = Find("candidate");
    EXPECT_EQ(record.State(), JobState::kFailed);
    ASSERT_TRUE(record.Failure());
    EXPECT_EQ(record.Failure()->stage, JobFailureStage::kStorage);
    EXPECT_FALSE(record.Result());
    EXPECT_FALSE(m_store->Retention("candidate"));
    m_store->SweepExpired();
    EXPECT_EQ(m_store->UsedSize(), 0U);
}

TEST_F(JobRegistryTest, UtcExpiryIsAuthoritativeWhenTheMonotonicProjectionHasAlreadyElapsed)
{
    m_jobs.reset();
    m_store.reset();
    std::atomic<std::int64_t> utcElapsed{0};
    m_storeOptions.utcNow = [&utcElapsed] {
        return storage::FileTimePoint(std::chrono::seconds(1700000000)) + std::chrono::milliseconds(utcElapsed.load());
    };
    m_store = std::make_unique<JobResultStore>(m_storeOptions);
    m_jobs = std::make_unique<JobRegistry>(m_options, *m_store);
    ASSERT_TRUE(Create("utc"));
    ASSERT_TRUE(m_jobs->MarkRunning("utc"));
    ASSERT_TRUE(m_jobs->CompleteTask("utc", MakeTaskResult()));
    m_elapsed = 100;
    EXPECT_FALSE(Find("utc").ResultExpired());
    EXPECT_TRUE(std::holds_alternative<JobResultLease>(m_jobs->AcquireResult("utc")));
    utcElapsed = 20;
    EXPECT_TRUE(Find("utc").ResultExpired());
    const auto expired = m_jobs->AcquireResult("utc");
    ASSERT_TRUE(std::holds_alternative<JobResultFailure>(expired));
    EXPECT_EQ(std::get<JobResultFailure>(expired).code, JobResultCode::kExpired);
    m_jobs->CleanupTerminalJobs();
    EXPECT_EQ(m_store->UsedSize(), 0U);
    // 注入时钟捕获的局部对象须晚于所有 Store 方法及租约使用期销毁。
    m_jobs.reset();
    m_store.reset();
}

TEST_F(JobRegistryTest, BinaryResultIsSeparateFromStatusAndCarriesActualReceipt)
{
    const std::string bytes(
        "\0\xff"
        "abc",
        5
    );
    ASSERT_TRUE(Create("a"));
    ASSERT_TRUE(m_jobs->MarkRunning("a"));
    auto receiver = ReceiveResult("a", bytes);
    ASSERT_TRUE(m_jobs->CompleteTask("a", FinishResult("a", receiver)));
    const auto record = m_jobs->FindJob("a");
    ASSERT_TRUE(record);
    if (record) {
        EXPECT_EQ(record->State(), JobState::kSucceeded);
        ASSERT_TRUE(record->Result());
        const auto& metadata = record->Result();
        if (metadata) {
            EXPECT_EQ(metadata->size, bytes.size());
            EXPECT_EQ(metadata->receipt.pluginInstanceId, "00000000-0000-4000-8000-000000000001");
        }
    }
    auto result = m_jobs->AcquireResult("a");
    ASSERT_TRUE(std::holds_alternative<JobResultLease>(result));
    EXPECT_EQ(Read(std::get<JobResultLease>(result)), bytes);
    EXPECT_EQ(m_store->UsedSize(), bytes.size());
}
TEST_F(JobRegistryTest, PublishingTerminationRetainsKnownFailureWhileCompletionIsPaused)
{
    using execution_contract::ExecutionCode;
    using execution_contract::ExecutionFact;
    for (const auto fact : {ExecutionFact::kMayContinue, ExecutionFact::kNotStarted}) {
        for (const bool sweep : {false, true}) {
            auto samples = std::make_shared<std::atomic<std::size_t>>(0);
            m_options.clockNow = [this, samples] {
                // FindJob 不再采单调时钟；领取 Publishing 后首次期限采样在表锁外，固定此调度窗口。
                if (samples->fetch_add(1) == 0) {
                    storageGate.Block(SlowOperation::kClock);
                }
                return JobTimePoint{} + std::chrono::milliseconds(m_elapsed.load());
            };
            m_jobs = std::make_unique<JobRegistry>(m_options, *m_store);
            m_elapsed = 0;
            ASSERT_TRUE(Create("publishing", 32, JobTimePoint{} + 1ms));
            samples->store(100);
            ASSERT_TRUE(m_jobs->MarkRunning("publishing"));
            samples->store(0);
            storageGate.Arm(SlowOperation::kClock);
            auto completion = std::async(std::launch::async, [this, fact] {
                return m_jobs->CompleteTask(
                    "publishing", TaskOutcome::Failed(ExecutionCode::kTransportFailure, "执行结果未知", fact)
                );
            });
            const bool paused = storageGate.Wait();
            if (!paused) {
                storageGate.Release();
                completion.wait();
                FAIL() << "完成通知未进入发布竞争窗口";
            }
            EXPECT_EQ(Find("publishing").State(), JobState::kPublishing);
            m_elapsed = 1;
            if (sweep) {
                EXPECT_EQ(m_jobs->CleanupTerminalJobs().timedOutJobs, 1U);
            } else {
                EXPECT_TRUE(m_jobs->CancelJob("publishing"));
            }
            const auto record = Find("publishing");
            storageGate.Release();
            EXPECT_FALSE(completion.get());
            ASSERT_TRUE(record.Failure());
            EXPECT_EQ(record.Failure()->execution.fact, fact);
            EXPECT_EQ(record.Failure()->execution.code, sweep ? ExecutionCode::kTimeout : ExecutionCode::kCancelled);
            EXPECT_EQ(Find("publishing").Failure()->execution.fact, fact);
            EXPECT_EQ(m_store->Snapshot().reservedSize, 0U);
        }
    }
}
TEST_F(JobRegistryTest, CapacityRefusalPreservesUnexpiredResultsAndRollsBackPendingReservations)
{
    ASSERT_TRUE(Create("a"));
    ASSERT_TRUE(m_jobs->MarkRunning("a"));
    auto receiver = ReceiveResult("a", std::string(32, 'a'));
    ASSERT_TRUE(m_jobs->CompleteTask("a", FinishResult("a", receiver)));
    ASSERT_TRUE(Create("b"));
    EXPECT_FALSE(Create("c"));
    EXPECT_EQ(m_store->UsedSize(), 64U);
    EXPECT_TRUE(std::holds_alternative<JobResultLease>(m_jobs->AcquireResult("a")));
    EXPECT_TRUE(m_jobs->RemovePendingJob("b"));
    EXPECT_EQ(m_store->UsedSize(), 32U);
    EXPECT_TRUE(Create("c"));
}
TEST_F(JobRegistryTest, ExpiredResultRejectsNewDownloadsWhileExistingLeaseRetainsPhysicalBytes)
{
    ASSERT_TRUE(Create("a"));
    ASSERT_TRUE(m_jobs->MarkRunning("a"));
    auto receiver = ReceiveResult("a", std::string(32, 'a'));
    ASSERT_TRUE(m_jobs->CompleteTask("a", FinishResult("a", receiver)));
    auto result = m_jobs->AcquireResult("a");
    ASSERT_TRUE(std::holds_alternative<JobResultLease>(result));
    m_elapsed = 20;
    auto expired = m_jobs->AcquireResult("a");
    ASSERT_TRUE(std::holds_alternative<JobResultFailure>(expired));
    EXPECT_EQ(std::get<JobResultFailure>(expired).code, JobResultCode::kExpired);
    m_jobs->CleanupTerminalJobs();
    EXPECT_EQ(Read(std::get<JobResultLease>(result)), std::string(32, 'a'));
    EXPECT_EQ(m_store->UsedSize(), 32U);
    m_elapsed = 30;
    m_jobs->CleanupTerminalJobs();
    EXPECT_FALSE(m_jobs->FindJob("a"));
    result = JobResultFailure{};
    EXPECT_EQ(m_store->UsedSize(), 0U);
}
TEST_F(JobRegistryTest, RetentionExpiresAtTheExactMonotonicDeadline)
{
    ASSERT_TRUE(Create("a"));
    ASSERT_TRUE(m_jobs->MarkRunning("a"));
    auto receiver = ReceiveResult("a", "result");
    ASSERT_TRUE(m_jobs->CompleteTask("a", FinishResult("a", receiver)));
    m_elapsed = 19;
    EXPECT_TRUE(std::holds_alternative<JobResultLease>(m_jobs->AcquireResult("a")));
    m_elapsed = 20;
    EXPECT_EQ(std::get<JobResultFailure>(m_jobs->AcquireResult("a")).code, JobResultCode::kExpired);
}
TEST_F(JobRegistryTest, WrongEncodingOrReceiptAndOversizedSuccessBecomeFailures)
{
    for (int index = 0; index < 3; ++index) {
        const auto id = std::to_string(index);
        ASSERT_TRUE(Create(id, 4));
        auto outcome = MakeTaskResult("bytes");
        if (index == 0) {
            outcome = TaskOutcome::Succeeded(
                execution_contract::PayloadEncoding::kJson, payload::Payload("ok"), {},
                execution_contract::ExecutionReceipt{
                    test::MakeJobInvocation().selected.selection.release, "binary.copy",
                    "00000000-0000-4000-8000-000000000001"
                }
            );
        } else if (index == 1) {
            outcome = {TaskSuccess{execution_contract::PayloadEncoding::kProtobuf, payload::Payload("ok"), {}}, {}};
        }
        EXPECT_TRUE(m_jobs->CompleteTask(id, std::move(outcome)));
        EXPECT_EQ(Find(id).State(), JobState::kFailed);
        EXPECT_EQ(m_store->UsedSize(), 0U);
        m_elapsed.fetch_add(10);
        m_jobs->CleanupTerminalJobs();
    }
}
TEST_F(JobRegistryTest, RunningTimeoutRejectsLateSuccessAndReleasesReservation)
{
    ASSERT_TRUE(Create("a", 32, JobTimePoint{} + 1ms));
    ASSERT_TRUE(m_jobs->MarkRunning("a"));
    auto receiver = ReceiveResult("a", "result");
    auto outcome = FinishResult("a", receiver);
    ASSERT_TRUE(outcome.IsSucceeded());
    m_elapsed = 1;
    EXPECT_EQ(m_jobs->CleanupTerminalJobs().timedOutJobs, 1U);
    EXPECT_EQ(m_store->UsedSize(), 6U);
    EXPECT_TRUE(Find("a").ExecutionMayContinue());
    EXPECT_FALSE(m_jobs->CompleteTask("a", std::move(outcome)));
    EXPECT_EQ(Find("a").State(), JobState::kTimedOut);
    EXPECT_EQ(m_store->UsedSize(), 0U);
}

TEST_F(JobRegistryTest, ReservedResultCompletionRechecksDeadlineAfterFinish)
{
    ASSERT_TRUE(Create("a", 32, JobTimePoint{} + 5ms));
    ASSERT_TRUE(m_jobs->MarkRunning("a"));
    auto receiver = ReceiveResult("a", "data");
    auto outcome = FinishResult("a", receiver);
    ASSERT_TRUE(outcome.IsSucceeded());
    EXPECT_EQ(Find("a").State(), JobState::kRunning);
    EXPECT_EQ(m_store->UsedSize(), 4U);
    m_elapsed.store(5);
    ASSERT_TRUE(m_jobs->CompleteTask("a", std::move(outcome)));
    EXPECT_EQ(Find("a").State(), JobState::kTimedOut);
    EXPECT_EQ(Find("a").Failure()->stage, JobFailureStage::kDeadline);
    EXPECT_EQ(m_store->UsedSize(), 0U);
    EXPECT_EQ(std::get<JobResultFailure>(m_jobs->AcquireResult("a")).code, JobResultCode::kFailed);
}

TEST_F(JobRegistryTest, FallbackPublicationFailureHasStorageOriginAndNoReadableSuccess)
{
    ASSERT_TRUE(Create("a"));
    ASSERT_EQ(chmod(m_directory.c_str(), 0500), 0);
    const auto completed = m_jobs->CompleteTask("a", MakeTaskResult());
    EXPECT_EQ(chmod(m_directory.c_str(), 0700), 0);
    ASSERT_TRUE(completed);
    EXPECT_EQ(Find("a").State(), JobState::kFailed);
    EXPECT_EQ(Find("a").Failure()->stage, JobFailureStage::kStorage);
    EXPECT_EQ(m_store->UsedSize(), 0U);
    EXPECT_EQ(std::get<JobResultFailure>(m_jobs->AcquireResult("a")).code, JobResultCode::kFailed);
}
TEST_F(JobRegistryTest, ConcurrentDuplicateCompletionsCommitReservedResultExactlyOnce)
{
    ASSERT_TRUE(Create("a"));
    ASSERT_TRUE(m_jobs->MarkRunning("a"));
    auto receiver = ReceiveResult("a", "data");
    auto firstOutcome = FinishResult("a", receiver);
    ASSERT_TRUE(firstOutcome.IsSucceeded());
    auto duplicate = m_store->Acquire("a");
    ASSERT_TRUE(std::holds_alternative<JobResultLease>(duplicate));
    const auto& success = std::get<TaskSuccess>(firstOutcome.value);
    auto secondOutcome = TaskOutcome::Succeeded(
        success.resultEncoding, payload::Payload(std::get<JobResultLease>(std::move(duplicate))), {}, success.receipt
    );
    std::atomic<int> accepted{0};
    std::thread first([&] { accepted += m_jobs->CompleteTask("a", std::move(firstOutcome)); });
    std::thread second([&] { accepted += m_jobs->CompleteTask("a", std::move(secondOutcome)); });
    first.join();
    second.join();
    EXPECT_EQ(accepted.load(), 1);
    auto result = m_jobs->AcquireResult("a");
    ASSERT_TRUE(std::holds_alternative<JobResultLease>(result));
    const auto bytes = Read(std::get<JobResultLease>(result));
    EXPECT_EQ(bytes, "data");
    EXPECT_EQ(m_store->UsedSize(), bytes.size());
}
TEST_F(JobRegistryTest, SlowDiskWatermarkDoesNotBlockQueriesAndAdmissionResamplesDeadline)
{
    ASSERT_TRUE(Create("a"));
    storageGate.Arm(SlowOperation::kStat);
    bool accepted = true;
    std::thread admission([&] { accepted = Create("b", 32, JobTimePoint{} + 5ms); });
    EXPECT_TRUE(storageGate.Wait());
    auto query = std::async(std::launch::async, [&] { return m_jobs->FindJob("a"); });
    EXPECT_EQ(query.wait_for(50ms), std::future_status::ready);
    m_elapsed.store(10);
    storageGate.Release();
    admission.join();
    EXPECT_FALSE(accepted);
    EXPECT_TRUE(query.get());
    EXPECT_EQ(m_jobs->JobCount(), 1U);
}

TEST_F(JobRegistryTest, SlowUnlinkDoesNotHoldJobTableLock)
{
    ASSERT_TRUE(Create("a"));
    ASSERT_TRUE(m_jobs->MarkRunning("a"));
    auto receiver = ReceiveResult("a", "data");
    ASSERT_TRUE(m_jobs->CompleteTask("a", FinishResult("a", receiver)));
    m_elapsed.store(21);
    storageGate.Arm(SlowOperation::kUnlink);
    std::thread cleanup([&] { m_jobs->CleanupTerminalJobs(); });
    EXPECT_TRUE(storageGate.Wait());
    auto query = std::async(std::launch::async, [&] { return m_jobs->FindJob("a"); });
    EXPECT_EQ(query.wait_for(50ms), std::future_status::ready);
    storageGate.Release();
    cleanup.join();
    const auto record = query.get();
    ASSERT_TRUE(record);
    if (record) {
        EXPECT_TRUE(record->ResultExpired());
    }
    EXPECT_EQ(m_store->UsedSize(), 0U);
}

TEST_F(JobRegistryTest, ReceivingDeadlineIsVisibleWhileFsyncRemainsBlocked)
{
    ASSERT_TRUE(Create("a", 32, JobTimePoint{} + 5ms));
    ASSERT_TRUE(m_jobs->MarkRunning("a"));
    auto receiver = ReceiveResult("a", "data");
    storageGate.Arm(SlowOperation::kSync);
    bool accepted = true;
    std::thread completion([&] {
        auto outcome = FinishResult("a", receiver);
        EXPECT_FALSE(outcome.IsSucceeded());
        accepted = m_jobs->CompleteTask("a", std::move(outcome));
    });
    EXPECT_TRUE(storageGate.Wait());
    EXPECT_EQ(Find("a").State(), JobState::kRunning);
    EXPECT_EQ(std::get<JobResultFailure>(m_jobs->AcquireResult("a")).code, JobResultCode::kNotReady);
    m_elapsed.store(10);
    EXPECT_EQ(m_jobs->CleanupTerminalJobs().timedOutJobs, 1U);
    EXPECT_EQ(Find("a").State(), JobState::kTimedOut);
    EXPECT_EQ(Find("a").Failure()->stage, JobFailureStage::kDeadline);
    EXPECT_EQ(m_store->UsedSize(), 32U);
    storageGate.Release();
    completion.join();
    EXPECT_FALSE(accepted);
    EXPECT_EQ(Find("a").State(), JobState::kTimedOut);
    EXPECT_EQ(m_store->UsedSize(), 0U);
}

TEST_F(JobRegistryTest, ReceivingCancellationWinsWhileFsyncRemainsBlocked)
{
    ASSERT_TRUE(Create("a"));
    ASSERT_TRUE(m_jobs->MarkRunning("a"));
    auto receiver = ReceiveResult("a", "data");
    storageGate.Arm(SlowOperation::kSync);
    bool accepted = true;
    std::thread completion([&] {
        auto outcome = FinishResult("a", receiver);
        EXPECT_FALSE(outcome.IsSucceeded());
        accepted = m_jobs->CompleteTask("a", std::move(outcome));
    });
    EXPECT_TRUE(storageGate.Wait());
    EXPECT_EQ(Find("a").State(), JobState::kRunning);
    auto cancellation = std::async(std::launch::async, [&] { return m_jobs->CancelJob("a"); });
    const bool cancelledWhileBlocked = cancellation.wait_for(50ms) == std::future_status::ready;
    EXPECT_TRUE(cancelledWhileBlocked);
    if (cancelledWhileBlocked) {
        EXPECT_EQ(Find("a").State(), JobState::kCancelled);
        EXPECT_EQ(Find("a").Failure()->stage, JobFailureStage::kCancellation);
        EXPECT_EQ(m_store->UsedSize(), 32U);
    }
    storageGate.Release();
    completion.join();
    EXPECT_TRUE(cancellation.get());
    EXPECT_FALSE(accepted);
    EXPECT_EQ(Find("a").State(), JobState::kCancelled);
    EXPECT_EQ(m_store->EntryCount(), 0U);
    EXPECT_EQ(m_store->UsedSize(), 0U);
    auto result = m_jobs->AcquireResult("a");
    ASSERT_TRUE(std::holds_alternative<JobResultFailure>(result));
    EXPECT_EQ(std::get<JobResultFailure>(result).code, JobResultCode::kFailed);
}

TEST_F(JobRegistryTest, RootStreamWritesReservedFinalFileAndCompletesWithoutSecondPublication)
{
    ASSERT_TRUE(Create("a"));
    ASSERT_TRUE(m_jobs->MarkRunning("a"));
    auto reference = MakeTaskResult("data");
    const auto& expected = std::get<TaskSuccess>(reference.value);
    auto begun = m_jobs->ReceiveResult("a", expected.resultEncoding, 4);
    ASSERT_TRUE(std::holds_alternative<payload::PayloadReceiver>(begun));
    auto receiver = std::get<payload::PayloadReceiver>(std::move(begun));
    ASSERT_FALSE(receiver.Write("data"));
    auto complete = receiver.Finish();
    ASSERT_TRUE(std::holds_alternative<payload::Payload>(complete));
    auto body = std::get<payload::Payload>(std::move(complete));
    EXPECT_TRUE(body.PublishedToken(*m_store, "a").has_value());
    EXPECT_FALSE(body.IsMemory());
    EXPECT_EQ(m_store->EntryCount(), 1U);
    EXPECT_EQ(m_store->UsedSize(), 4U);
    EXPECT_EQ(m_store->Snapshot().activeReaders, 0U);
    ASSERT_TRUE(m_jobs->CompleteTask(
        "a", TaskOutcome::Succeeded(expected.resultEncoding, std::move(body), "", expected.receipt)
    ));
    const auto completed = Find("a");
    EXPECT_EQ(completed.State(), JobState::kSucceeded);
    if (!completed.Result()) {
        FAIL() << "成功结果缺少存储元数据";
    }
    EXPECT_EQ(completed.Result()->size, 4U);
    auto download = m_jobs->AcquireResult("a");
    ASSERT_TRUE(std::holds_alternative<JobResultLease>(download));
    EXPECT_EQ(Read(std::get<JobResultLease>(download)), "data");
}

TEST_F(JobRegistryTest, CancelledRootReceiverCannotPublishLateFile)
{
    ASSERT_TRUE(Create("a"));
    ASSERT_TRUE(m_jobs->MarkRunning("a"));
    constexpr auto schema = execution_contract::PayloadEncoding::kProtobuf;
    auto begun = m_jobs->ReceiveResult("a", schema, 4);
    ASSERT_TRUE(std::holds_alternative<payload::PayloadReceiver>(begun));
    auto receiver = std::get<payload::PayloadReceiver>(std::move(begun));
    ASSERT_FALSE(receiver.Write("da"));
    ASSERT_TRUE(m_jobs->CancelJob("a"));
    EXPECT_EQ(m_store->UsedSize(), 32U);
    ASSERT_FALSE(receiver.Write("ta"));
    EXPECT_TRUE(std::holds_alternative<storage::FileFailure>(receiver.Finish()));
    EXPECT_EQ(m_store->UsedSize(), 0U);
    EXPECT_EQ(Find("a").State(), JobState::kCancelled);
}

TEST_F(JobRegistryTest, FallbackNativeResultUsesSameSchemaBudgetAndTerminalRules)
{
    ASSERT_TRUE(Create("a", 3));
    auto expected = MakeTaskResult("data");
    const auto& success = std::get<TaskSuccess>(expected.value);
    auto task = TaskOutcome::Succeeded(success.resultEncoding, payload::Payload("data"), "", success.receipt);
    EXPECT_TRUE(m_jobs->CompleteTask("a", std::move(task)));
    EXPECT_EQ(Find("a").State(), JobState::kFailed);
    EXPECT_EQ(m_store->UsedSize(), 0U);
    EXPECT_FALSE(m_jobs->CompleteTask("a", TaskOutcome::Failed(execution_contract::ExecutionCode::kCancelled, "late")));
}

TEST_F(JobRegistryTest, FallbackPublicationPreservesEmptyBinaryMultiChunkAndColdResults)
{
    m_jobs.reset();
    m_store.reset();
    m_storeOptions.maxFileSize = 2 * 1024 * 1024;
    m_storeOptions.maxTotalSize = 8 * 1024 * 1024;
    m_store = std::make_unique<JobResultStore>(m_storeOptions);
    m_options.maxAdmittedJobs = 4;
    m_jobs = std::make_unique<JobRegistry>(m_options, *m_store);
    const std::vector<std::string> bodies{{}, std::string("a\0b", 3), std::string(1024 * 1024 + 17, 'm')};
    for (std::size_t index = 0; index < bodies.size(); ++index) {
        const auto jobId = "hot-" + std::to_string(index);
        ASSERT_TRUE(Create(jobId, m_storeOptions.maxFileSize));
        ASSERT_TRUE(m_jobs->CompleteTask(jobId, MakeTaskResult(bodies[index])));
        auto result = m_jobs->AcquireResult(jobId);
        ASSERT_TRUE(std::holds_alternative<JobResultLease>(result));
        EXPECT_EQ(Read(std::get<JobResultLease>(result)), bodies[index]);
    }
    storage::FileStoreOptions sourceOptions;
    sourceOptions.directory = m_directory / "source";
    sourceOptions.minFreeSize = 0;
    storage::FileStore source(sourceOptions);
    auto outcome = MakeTaskResult(bodies.back());
    auto& success = std::get<TaskSuccess>(outcome.value);
    ASSERT_FALSE(success.result.Spill(source));
    EXPECT_FALSE(success.result.IsMemory());
    ASSERT_TRUE(Create("cold", m_storeOptions.maxFileSize));
    ASSERT_TRUE(m_jobs->CompleteTask("cold", std::move(outcome)));
    auto result = m_jobs->AcquireResult("cold");
    ASSERT_TRUE(std::holds_alternative<JobResultLease>(result));
    EXPECT_EQ(Read(std::get<JobResultLease>(result)), bodies.back());
}

TEST_F(JobRegistryTest, RootReceiverRejectsWrongSchemaLengthAndDuplicateWriter)
{
    ASSERT_TRUE(Create("a"));
    ASSERT_TRUE(m_jobs->MarkRunning("a"));
    constexpr auto schema = execution_contract::PayloadEncoding::kProtobuf;
    auto wrong = m_jobs->ReceiveResult("a", execution_contract::PayloadEncoding::kJson, 4);
    EXPECT_TRUE(std::holds_alternative<ResultStoreFailure>(wrong));
    EXPECT_TRUE(std::holds_alternative<ResultStoreFailure>(m_jobs->ReceiveResult("a", schema, 33)));
    auto first = m_jobs->ReceiveResult("a", schema, 4);
    EXPECT_TRUE(std::holds_alternative<payload::PayloadReceiver>(first));
    EXPECT_TRUE(std::holds_alternative<ResultStoreFailure>(m_jobs->ReceiveResult("a", schema, 4)));
}

TEST_F(JobRegistryTest, CompletionWaitReturnsOnlyAfterReservedResultFinishes)
{
    ASSERT_TRUE(Create("a"));
    ASSERT_TRUE(m_jobs->MarkRunning("a"));
    auto receiver = ReceiveResult("a", "data");
    storageGate.Arm(SlowOperation::kSync);
    bool committed = false;
    std::thread completion([&] { committed = m_jobs->CompleteTask("a", FinishResult("a", receiver)); });
    EXPECT_TRUE(storageGate.Wait());
    auto waiting = std::async(std::launch::async, [&] {
        return m_jobs->WaitForCompletion("a", JobTimePoint::clock::now() + 2s, {});
    });
    EXPECT_EQ(Find("a").State(), JobState::kRunning);
    EXPECT_EQ(waiting.wait_for(50ms), std::future_status::timeout);
    storageGate.Release();
    completion.join();
    EXPECT_TRUE(committed);
    ASSERT_EQ(waiting.wait_for(500ms), std::future_status::ready);
    auto result = waiting.get();
    ASSERT_TRUE(std::holds_alternative<JobRecord>(result));
    EXPECT_EQ(std::get<JobRecord>(result).State(), JobState::kSucceeded);
    auto published = m_jobs->AcquireResult("a");
    ASSERT_TRUE(std::holds_alternative<JobResultLease>(published));
    EXPECT_EQ(Read(std::get<JobResultLease>(published)), "data");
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
    ASSERT_TRUE(m_jobs->CompleteTask("a", FinishResult("a", receiver)));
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
        auto expectedStage = JobFailureStage::kCancellation;
        if (reason == ExecutionCode::kTimeout) {
            expectedState = JobState::kTimedOut;
            expectedStage = JobFailureStage::kDeadline;
        } else if (reason == ExecutionCode::kStopping) {
            expectedState = JobState::kFailed;
            expectedStage = JobFailureStage::kShutdown;
        }
        const auto result = m_jobs->WaitForCompletion(jobId, JobTimePoint::clock::now() + 1s, {});
        ASSERT_TRUE(std::holds_alternative<JobRecord>(result));
        const auto& record = std::get<JobRecord>(result);
        EXPECT_EQ(record.State(), expectedState);
        EXPECT_EQ(record.Failure()->execution.code, reason);
        EXPECT_EQ(record.Failure()->stage, expectedStage);
        EXPECT_TRUE(record.ExecutionMayContinue());
        EXPECT_FALSE(m_jobs->CancelJob(jobId));
        EXPECT_EQ(Find(jobId).Failure()->execution.code, reason);
        EXPECT_EQ(m_store->UsedSize(), 0U);
        m_elapsed.fetch_add(100);
        m_jobs->CleanupTerminalJobs();
    }
    ASSERT_TRUE(Create("invalid", 32, JobTimePoint{} + 1s));
    EXPECT_FALSE(m_jobs->CancelJob("invalid", ExecutionCode::kInternal));
    EXPECT_EQ(Find("invalid").State(), JobState::kPending);
}

}  // namespace
}  // namespace dcp
