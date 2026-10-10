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
#include <thread>
#include <variant>

#include <gtest/gtest.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

#include "data/DataDigest.h"
#include "infra/identity/Uuid.h"
#include "job/JobRegistry.h"
#include "support/JobTestSupport.h"

namespace {
using dcp::execution_contract::ExecutionSuccess;
enum class SlowOperation
{
    kNone,
    kStat,
    kUnlink,
    kSync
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
class JobRegistryTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_directory = std::filesystem::temp_directory_path() / ("dcp-job-registry-" + GenerateUuidV4());
        JobResultStoreOptions storeOptions;
        storeOptions.directory = m_directory;
        storeOptions.maxTotalBytes = 64;
        storeOptions.maxResultBytes = 32;
        storeOptions.minFreeBytes = 0;
        m_store = std::make_unique<JobResultStore>(storeOptions);
        m_options.resultRetention = 20ms;
        m_options.failureRetention = 10ms;
        m_options.tombstoneRetention = 10ms;
        m_options.maxAdmittedJobs = 2;
        m_options.clockNow = [this] { return JobTimePoint{} + std::chrono::milliseconds(m_elapsed.load()); };
        m_options.wallClockNow = [this] { return JobWallTimePoint{} + std::chrono::milliseconds(m_wall.load()); };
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
        return !m_jobs->CreatePendingJob(
            id, test::MakeJobInvocation("input", budget),
            {"binary.result", 1, execution_contract::PayloadEncoding::kProtobuf}, deadline
        );
    }
    JobRecord Find(const std::string& id)
    {
        auto record = m_jobs->FindJob(id);
        if (!record) {
            throw std::runtime_error("Job 测试记录不存在");
        }
        return *record;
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
    std::atomic<std::int64_t> m_elapsed{0};
    std::atomic<std::int64_t> m_wall{0};
    std::filesystem::path m_directory;
    JobRegistryOptions m_options;
    std::unique_ptr<JobResultStore> m_store;
    std::unique_ptr<JobRegistry> m_jobs;
};

data::DataReference ResultReference(const std::string& bytes)
{
    return {GenerateUuidV4(), GenerateUuidV4(),
            GenerateUuidV4(), {"binary.result", 1, execution_contract::PayloadEncoding::kProtobuf},
            bytes.size(),     data::DataDigest::Sha256(bytes)};
}

execution_contract::ExecutionOutcome ReferencedResult(const data::DataReference& reference)
{
    return execution_contract::ExecutionOutcome::Succeeded(
        execution_contract::ExecutionPayload(reference), {},
        std::get<ExecutionSuccess>(test::MakeJobResult("").value).receipt
    );
}

TEST_F(JobRegistryTest, PublishesReferencedResultAndReleasesOwnedReadLease)
{
    const std::string bytes("a\0bc", 4);
    const auto reference = ResultReference(bytes);
    std::weak_ptr<int> lifetime;
    m_jobs = std::make_unique<JobRegistry>(
        m_options, *m_store,
        [&](const data::DataReference& requested, JobTimePoint, std::function<bool()> stop) -> data::DataReadResult {
            EXPECT_TRUE(requested == reference);
            EXPECT_FALSE(stop());
            auto permit = std::make_shared<int>(1);
            lifetime = permit;
            return data::DataReadLease(
                reference,
                [permit, bytes](
                    std::size_t offset, char* buffer, std::size_t length, std::size_t& read
                ) -> std::optional<data::DataFailure> {
                    std::memcpy(buffer, bytes.data() + offset, length);
                    read = length;
                    return std::nullopt;
                }
            );
        }
    );
    ASSERT_TRUE(Create("reference"));
    ASSERT_TRUE(m_jobs->MarkRunning("reference"));
    EXPECT_TRUE(m_jobs->CompleteJob("reference", ReferencedResult(reference)));
    EXPECT_TRUE(lifetime.expired());
    EXPECT_EQ(Find("reference").state, JobState::kSucceeded);
    auto result = m_jobs->AcquireResult("reference");
    ASSERT_TRUE(std::holds_alternative<JobResultLease>(result));
    EXPECT_EQ(Read(std::get<JobResultLease>(result)), bytes);
}

TEST_F(JobRegistryTest, CancellationDuringReferencedReadKeepsTerminalStateAndReleasesCapacity)
{
    const auto reference = ResultReference("data");
    bool observedStop = false;
    m_jobs = std::make_unique<JobRegistry>(
        m_options, *m_store,
        [&](const data::DataReference&, JobTimePoint, std::function<bool()> stop) -> data::DataReadResult {
            return data::DataReadLease(
                reference,
                [&, stop = std::move(stop
                    )](std::size_t, char*, std::size_t, std::size_t&) -> std::optional<data::DataFailure> {
                    EXPECT_TRUE(m_jobs->CancelJob("cancel-reference"));
                    observedStop = stop();
                    return data::DataFailure{data::DataCode::kCancelled, "测试读取被取消"};
                }
            );
        }
    );
    ASSERT_TRUE(Create("cancel-reference"));
    ASSERT_TRUE(m_jobs->MarkRunning("cancel-reference"));
    EXPECT_FALSE(m_jobs->CompleteJob("cancel-reference", ReferencedResult(reference)));
    EXPECT_TRUE(observedStop);
    EXPECT_EQ(Find("cancel-reference").state, JobState::kCancelled);
    EXPECT_EQ(m_store->UsedBytes(), 0U);
}

TEST_F(JobRegistryTest, ReferencedReadFailureAndWrongLeaseNeverPublishSuccess)
{
    const auto reference = ResultReference("data");
    for (const bool wrongIdentity : {false, true}) {
        m_jobs = std::make_unique<JobRegistry>(
            m_options, *m_store,
            [reference,
             wrongIdentity](const data::DataReference&, JobTimePoint, std::function<bool()>) -> data::DataReadResult {
                if (!wrongIdentity) {
                    return data::DataFailure{dcp::data::DataCode::kStorageFailure, "测试生产者不可用"};
                }
                auto wrong = reference;
                wrong.producerInstanceId = GenerateUuidV4();
                return data::DataReadLease(
                    wrong,
                    [](std::size_t, char*, std::size_t, std::size_t&) -> std::optional<data::DataFailure> {
                        ADD_FAILURE() << "不同生产者租约不能开始读取";
                        return data::DataFailure{data::DataCode::kStorageFailure, "测试不应读取"};
                    }
                );
            }
        );
        const auto id = wrongIdentity ? "wrong-lease" : "read-failure";
        ASSERT_TRUE(Create(id));
        ASSERT_TRUE(m_jobs->MarkRunning(id));
        EXPECT_TRUE(m_jobs->CompleteJob(id, ReferencedResult(reference)));
        EXPECT_EQ(Find(id).state, JobState::kFailed);
        EXPECT_EQ(Find(id).failureStage, JobFailureStage::kStorage);
        EXPECT_EQ(m_store->UsedBytes(), 0U);
    }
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
    ASSERT_TRUE(m_jobs->CompleteJob("a", test::MakeJobResult(bytes)));
    const auto record = m_jobs->FindJob("a");
    ASSERT_TRUE(record);
    if (record) {
        EXPECT_EQ(record->state, JobState::kSucceeded);
        ASSERT_TRUE(record->result);
        const auto& metadata = record->result;
        if (metadata) {
            EXPECT_EQ(metadata->bytes, bytes.size());
            EXPECT_EQ(metadata->receipt.pluginInstanceId, "00000000-0000-4000-8000-000000000001");
        }
    }
    auto result = m_jobs->AcquireResult("a");
    ASSERT_TRUE(std::holds_alternative<JobResultLease>(result));
    EXPECT_EQ(Read(std::get<JobResultLease>(result)), bytes);
    EXPECT_EQ(m_store->UsedBytes(), bytes.size());
}
TEST_F(JobRegistryTest, CapacityRefusalPreservesUnexpiredResultsAndRollsBackPendingReservations)
{
    ASSERT_TRUE(Create("a"));
    ASSERT_TRUE(m_jobs->CompleteJob("a", test::MakeJobResult(std::string(32, 'a'))));
    ASSERT_TRUE(Create("b"));
    EXPECT_FALSE(Create("c"));
    EXPECT_EQ(m_store->UsedBytes(), 64U);
    EXPECT_TRUE(std::holds_alternative<JobResultLease>(m_jobs->AcquireResult("a")));
    EXPECT_TRUE(m_jobs->RemovePendingJob("b"));
    EXPECT_EQ(m_store->UsedBytes(), 32U);
    EXPECT_TRUE(Create("c"));
}
TEST_F(JobRegistryTest, ExpiredResultRejectsNewDownloadsWhileExistingLeaseRetainsPhysicalBytes)
{
    ASSERT_TRUE(Create("a"));
    ASSERT_TRUE(m_jobs->CompleteJob("a", test::MakeJobResult(std::string(32, 'a'))));
    auto result = m_jobs->AcquireResult("a");
    ASSERT_TRUE(std::holds_alternative<JobResultLease>(result));
    m_elapsed = 20;
    auto expired = m_jobs->AcquireResult("a");
    ASSERT_TRUE(std::holds_alternative<JobResultFailure>(expired));
    EXPECT_EQ(std::get<JobResultFailure>(expired).code, JobResultCode::kExpired);
    m_jobs->CleanupTerminalJobs();
    EXPECT_EQ(Read(std::get<JobResultLease>(result)), std::string(32, 'a'));
    EXPECT_EQ(m_store->UsedBytes(), 32U);
    m_elapsed = 30;
    m_jobs->CleanupTerminalJobs();
    EXPECT_FALSE(m_jobs->FindJob("a"));
    result = JobResultFailure{};
    EXPECT_EQ(m_store->UsedBytes(), 0U);
}
TEST_F(JobRegistryTest, WallClockChangesDoNotChangePromisedRetention)
{
    ASSERT_TRUE(Create("a"));
    ASSERT_TRUE(m_jobs->CompleteJob("a", test::MakeJobResult()));
    m_wall = 1000000000;
    m_elapsed = 19;
    EXPECT_TRUE(std::holds_alternative<JobResultLease>(m_jobs->AcquireResult("a")));
    m_wall = -1000000000;
    m_elapsed = 20;
    EXPECT_EQ(std::get<JobResultFailure>(m_jobs->AcquireResult("a")).code, JobResultCode::kExpired);
}
TEST_F(JobRegistryTest, WrongSchemaOrReceiptAndOversizedSuccessBecomeFailures)
{
    for (int index = 0; index < 3; ++index) {
        const auto id = std::to_string(index);
        ASSERT_TRUE(Create(id, 4));
        auto outcome = test::MakeJobResult("bytes");
        if (index == 0) {
            outcome = execution_contract::ExecutionOutcome::Succeeded(
                {"wrong.schema", 1, execution_contract::PayloadEncoding::kProtobuf, "ok"}, {},
                execution_contract::ExecutionReceipt{
                    test::MakeJobInvocation().target, "binary.copy", "00000000-0000-4000-8000-000000000001"
                }
            );
        } else if (index == 1) {
            outcome = {
                execution_contract::ExecutionSuccess{
                    {"binary.result", 1, execution_contract::PayloadEncoding::kProtobuf, "ok"}, {}
                },
                {}
            };
        }
        EXPECT_TRUE(m_jobs->CompleteJob(id, std::move(outcome)));
        EXPECT_EQ(Find(id).state, JobState::kFailed);
        EXPECT_EQ(m_store->UsedBytes(), 0U);
        m_elapsed.fetch_add(10);
        m_jobs->CleanupTerminalJobs();
    }
}
TEST_F(JobRegistryTest, RunningTimeoutRejectsLateSuccessAndReleasesReservation)
{
    ASSERT_TRUE(Create("a", 32, JobTimePoint{} + 1ms));
    ASSERT_TRUE(m_jobs->MarkRunning("a"));
    m_elapsed = 1;
    EXPECT_EQ(m_jobs->CleanupTerminalJobs().timedOutJobs, 1U);
    EXPECT_EQ(m_store->UsedBytes(), 0U);
    EXPECT_TRUE(Find("a").executionMayContinue);
    EXPECT_FALSE(m_jobs->CompleteJob("a", test::MakeJobResult()));
    EXPECT_EQ(Find("a").state, JobState::kTimedOut);
}
TEST_F(JobRegistryTest, PublicationFailureHasStorageOriginAndNoReadableSuccess)
{
    ASSERT_TRUE(Create("a"));
    ASSERT_EQ(chmod(m_directory.c_str(), 0500), 0);
    const auto completed = m_jobs->CompleteJob("a", test::MakeJobResult());
    EXPECT_EQ(chmod(m_directory.c_str(), 0700), 0);
    ASSERT_TRUE(completed);
    EXPECT_EQ(Find("a").state, JobState::kFailed);
    EXPECT_EQ(Find("a").failureStage, JobFailureStage::kStorage);
    EXPECT_EQ(m_store->UsedBytes(), 0U);
    EXPECT_EQ(std::get<JobResultFailure>(m_jobs->AcquireResult("a")).code, JobResultCode::kFailed);
}
TEST_F(JobRegistryTest, ConcurrentDuplicateCompletionsPublishExactlyOnce)
{
    ASSERT_TRUE(Create("a"));
    std::atomic<int> accepted{0};
    std::thread first([&] { accepted += m_jobs->CompleteJob("a", test::MakeJobResult("first")); });
    std::thread second([&] { accepted += m_jobs->CompleteJob("a", test::MakeJobResult("second")); });
    first.join();
    second.join();
    EXPECT_EQ(accepted.load(), 1);
    auto result = m_jobs->AcquireResult("a");
    ASSERT_TRUE(std::holds_alternative<JobResultLease>(result));
    const auto bytes = Read(std::get<JobResultLease>(result));
    EXPECT_TRUE(bytes == "first" || bytes == "second");
    EXPECT_EQ(m_store->UsedBytes(), bytes.size());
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
    ASSERT_TRUE(m_jobs->CompleteJob("a", test::MakeJobResult("data")));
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
        EXPECT_TRUE(record->resultExpired);
    }
    EXPECT_EQ(m_store->UsedBytes(), 0U);
}

TEST_F(JobRegistryTest, PublishingDeadlineIsVisibleWhileFsyncRemainsBlocked)
{
    ASSERT_TRUE(Create("a", 32, JobTimePoint{} + 5ms));
    ASSERT_TRUE(m_jobs->MarkRunning("a"));
    storageGate.Arm(SlowOperation::kSync);
    bool accepted = true;
    std::thread completion([&] { accepted = m_jobs->CompleteJob("a", test::MakeJobResult("data")); });
    EXPECT_TRUE(storageGate.Wait());
    m_elapsed.store(10);
    EXPECT_EQ(m_jobs->CleanupTerminalJobs().timedOutJobs, 1U);
    EXPECT_EQ(Find("a").state, JobState::kTimedOut);
    EXPECT_EQ(Find("a").failureStage, JobFailureStage::kDeadline);
    EXPECT_EQ(m_store->UsedBytes(), 32U);
    storageGate.Release();
    completion.join();
    EXPECT_FALSE(accepted);
    EXPECT_EQ(Find("a").state, JobState::kTimedOut);
    EXPECT_EQ(m_store->UsedBytes(), 0U);
}

}  // namespace
}  // namespace dcp
