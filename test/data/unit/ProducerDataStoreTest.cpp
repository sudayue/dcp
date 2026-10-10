#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "data/DataDigest.h"
#include "data/DataOptions.h"
#include "data/ProducerDataStore.h"
#include "infra/identity/Uuid.h"

namespace dcp::data {
namespace {
using namespace std::chrono_literals;
class CleanupGate
{
    struct State
    {
        std::mutex mutex;
        std::condition_variable condition;
        bool entered = false;
        bool released = false;
    };
    struct Source
    {
        std::shared_ptr<State> state;
        explicit Source(std::shared_ptr<State> sharedState)
            : state(std::move(sharedState))
        {
        }
        ~Source()
        {
            std::unique_lock<std::mutex> lock(state->mutex);
            state->entered = true;
            state->condition.notify_all();
            state->condition.wait(lock, [this] { return state->released; });
        }
    };

public:
    CleanupGate()
        : m_state(std::make_shared<State>())
    {
    }
    ~CleanupGate() { Release(); }
    std::shared_ptr<void> KeepAlive() { return std::make_shared<Source>(m_state); }
    bool WaitEntered()
    {
        std::unique_lock<std::mutex> lock(m_state->mutex);
        return m_state->condition.wait_for(lock, 2s, [this] { return m_state->entered; });
    }
    void Release()
    {
        std::lock_guard<std::mutex> lock(m_state->mutex);
        m_state->released = true;
        m_state->condition.notify_all();
    }

private:
    std::shared_ptr<State> m_state;
};
class ProducerDataStoreTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_directory = std::filesystem::temp_directory_path() / ("dcp-data-test-" + GenerateUuidV4());
    }
    void TearDown() override { std::filesystem::remove_all(m_directory); }
    ProducerDataOptions Options()
    {
        ProducerDataOptions options;
        options.storage.directory = m_directory;
        options.storage.maxResultBytes = 16 * 1024 * 1024;
        options.storage.maxTotalBytes = 32 * 1024 * 1024;
        options.storage.minFreeBytes = 0;
        return options;
    }
    execution_contract::ExecutionPayload Payload(std::string bytes)
    {
        return {"test.data", 1, execution_contract::PayloadEncoding::kProtobuf, std::move(bytes)};
    }
    std::filesystem::path m_directory;
};
TEST_F(ProducerDataStoreTest, StreamsChecksDigestAndKeepsExistingBorrowAfterSourceRelease)
{
    ProducerDataStore store(GenerateUuidV4(), Options());
    const std::string bytes(2 * kChunkBytes + 13, '\0');
    auto published = store.Publish(Payload(bytes), GenerateUuidV4(), std::chrono::steady_clock::now() + 2s);
    ASSERT_TRUE(std::holds_alternative<DataReference>(published));
    const auto reference = std::get<DataReference>(published);
    EXPECT_EQ(reference.length, bytes.size());
    EXPECT_EQ(reference.sha256, DataDigest::Sha256(bytes));
    EXPECT_TRUE(store.Describe(reference));
    const auto acquired = store.Acquire(reference, std::chrono::steady_clock::now() + 1s);
    ASSERT_TRUE(std::holds_alternative<std::string>(acquired));
    const auto id = std::get<std::string>(acquired);
    auto borrowed = store.Borrow(reference, id);
    ASSERT_TRUE(borrowed);
    EXPECT_TRUE(store.ReleaseSource(reference));
    EXPECT_FALSE(store.Describe(reference));
    EXPECT_TRUE(std::holds_alternative<DataFailure>(store.Acquire(reference, std::chrono::steady_clock::now() + 1s)));
    std::string actual(bytes.size(), 'x');
    std::size_t read = 0;
    std::string error;
    EXPECT_TRUE(borrowed->Read(0, actual.data(), actual.size(), read, error)) << error;
    EXPECT_EQ(read, bytes.size());
    EXPECT_EQ(actual, bytes);
    EXPECT_TRUE(store.Release(reference, id));
    EXPECT_EQ(store.Snapshot().storage.usedBytes, bytes.size());
    borrowed.reset();
    EXPECT_EQ(store.Snapshot().storage.usedBytes, 0U);
}
TEST_F(ProducerDataStoreTest, PublicationDoesNotBorrowReadCapacityForDigest)
{
    auto options = Options();
    options.maxLeases = 1;
    ProducerDataStore store(GenerateUuidV4(), options);
    const auto deadline = std::chrono::steady_clock::now() + 2s;
    const auto published = store.Publish(Payload("first"), GenerateUuidV4(), deadline);
    ASSERT_TRUE(std::holds_alternative<DataReference>(published));
    const auto reference = std::get<DataReference>(published);
    const auto acquired = store.Acquire(reference, deadline);
    ASSERT_TRUE(std::holds_alternative<std::string>(acquired));
    auto borrowed = store.Borrow(reference, std::get<std::string>(acquired));
    ASSERT_TRUE(borrowed);
    ASSERT_TRUE(store.Release(reference, std::get<std::string>(acquired)));
    EXPECT_EQ(store.Snapshot().leases, 0U);
    EXPECT_EQ(store.Snapshot().storage.activeDownloads, 1U);
    const auto next = store.Publish(Payload("second"), GenerateUuidV4(), deadline);
    ASSERT_TRUE(std::holds_alternative<DataReference>(next));
    EXPECT_EQ(std::get<DataReference>(next).sha256, DataDigest::Sha256("second"));
}
TEST_F(ProducerDataStoreTest, RejectsChangedLengthDigestSchemaAndProcess)
{
    ProducerDataStore store(GenerateUuidV4(), Options());
    const auto published = store.Publish(Payload("abc"), GenerateUuidV4(), std::chrono::steady_clock::now() + 2s);
    ASSERT_TRUE(std::holds_alternative<DataReference>(published));
    const auto reference = std::get<DataReference>(published);
    auto altered = reference;
    altered.length = 1;
    EXPECT_FALSE(store.Describe(altered));
    altered = reference;
    altered.sha256.assign(64, 'a');
    EXPECT_FALSE(store.Describe(altered));
    altered = reference;
    altered.schema.version = 2;
    EXPECT_FALSE(store.Describe(altered));
    altered = reference;
    altered.producerInstanceId = GenerateUuidV4();
    EXPECT_TRUE(std::holds_alternative<DataFailure>(store.Acquire(altered, std::chrono::steady_clock::now() + 1s)));
    altered = reference;
    altered.nodeInstanceId = GenerateUuidV4();
    EXPECT_FALSE(store.Describe(altered));
    EXPECT_EQ(DataDigest::Sha256("abc"), "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
}
TEST_F(ProducerDataStoreTest, CloseAndExpiryKeepPhysicalResourcesUntilBorrowEnds)
{
    auto store = std::make_unique<ProducerDataStore>(GenerateUuidV4(), Options());
    const auto deadline = std::chrono::steady_clock::now() + 1s;
    auto retained = std::make_shared<int>(7);
    const std::weak_ptr<int> lifetime = retained;
    const auto published = store->Publish(Payload("lease"), GenerateUuidV4(), deadline, retained);
    retained.reset();
    ASSERT_TRUE(std::holds_alternative<DataReference>(published));
    const auto reference = std::get<DataReference>(published);
    auto acquired = store->Acquire(reference, deadline);
    ASSERT_TRUE(std::holds_alternative<std::string>(acquired));
    auto borrowed = store->Borrow(reference, std::get<std::string>(acquired));
    ASSERT_TRUE(borrowed);
    store->Sweep(deadline + 1ms);
    EXPECT_FALSE(store->Describe(reference));
    EXPECT_EQ(store->Snapshot().storage.usedBytes, 5U);
    EXPECT_FALSE(lifetime.expired());
    store->Close();
    EXPECT_TRUE(std::holds_alternative<DataFailure>(store->Acquire(reference, deadline + 1s)));
    store.reset();
    std::string actual(5, '\0');
    std::size_t read = 0;
    std::string error;
    EXPECT_TRUE(borrowed->Read(0, actual.data(), 5, read, error));
    EXPECT_EQ(actual, "lease");
    borrowed.reset();
    EXPECT_TRUE(lifetime.expired());
}
TEST_F(ProducerDataStoreTest, AcquiredLeaseSurvivesPublicationExpiryAndScopeCancellationIsExact)
{
    ProducerDataStore store(GenerateUuidV4(), Options());
    const DataOrigin origin{GenerateUuidV4(), GenerateUuidV4()};
    const auto& taskId = origin.taskId;
    const auto publicationExpiry = std::chrono::steady_clock::now() + 200ms;
    auto published = store.Publish(Payload("queue"), GenerateUuidV4(), publicationExpiry, {}, origin);
    ASSERT_TRUE(std::holds_alternative<DataReference>(published));
    const auto reference = std::get<DataReference>(published);
    auto acquired = store.Acquire(reference, publicationExpiry + 1s);
    ASSERT_TRUE(std::holds_alternative<std::string>(acquired));
    const auto leaseId = std::get<std::string>(acquired);
    auto old = taskId;
    old = GenerateUuidV4();
    store.CancelTask(old);
    EXPECT_TRUE(store.Describe(reference));
    store.Sweep(publicationExpiry + 1ms);
    auto borrowed = store.Borrow(reference, leaseId);
    ASSERT_TRUE(borrowed);
    EXPECT_FALSE(store.Describe(reference));
    store.CancelTask(taskId);
    EXPECT_FALSE(store.Borrow(reference, leaseId));
    EXPECT_EQ(store.Snapshot().storage.usedBytes, 5U);
    borrowed.reset();
    EXPECT_EQ(store.Snapshot().storage.usedBytes, 0U);
}

TEST_F(ProducerDataStoreTest, StreamFailureAndWrongDigestNeverPublishAndReturnReservedCapacity)
{
    auto options = Options().storage;
    BlobStore store(options);
    const auto failure = store.Reserve("truncated", 8);
    ASSERT_FALSE(failure);
    EXPECT_TRUE(std::holds_alternative<BlobFailure>(store.Publish(
        "truncated", 8,
        [](std::size_t, char*, std::size_t, std::size_t& read, std::string&) {
            read = 0;
            return true;
        }
    )));
    EXPECT_EQ(store.UsedBytes(), 0U);
    EXPECT_TRUE(std::holds_alternative<BlobFailure>(store.Acquire("truncated")));
    ASSERT_FALSE(store.Reserve("digest", 8));
    EXPECT_TRUE(std::holds_alternative<BlobFailure>(store.Publish(
        "digest", 8,
        [](std::size_t, char* buffer, std::size_t length, std::size_t& read, std::string&) {
            std::fill_n(buffer, length, 'a');
            read = length;
            return true;
        },
        std::string(64, 'a')
    )));
    EXPECT_EQ(store.UsedBytes(), 0U);
    EXPECT_EQ(store.EntryCount(), 0U);
}

TEST_F(ProducerDataStoreTest, ReferenceInputAndFailedPublicationLeaveNoRegistrationOrIndex)
{
    auto options = Options();
    options.storage.maxResultBytes = 3;
    options.maxObjects = 1;
    options.maxLeases = 1;
    ProducerDataStore store(GenerateUuidV4(), options);
    const auto now = std::chrono::steady_clock::now();
    const DataOrigin origin{GenerateUuidV4(), GenerateUuidV4()};
    for (int attempt = 0; attempt < 8; ++attempt) {
        const auto failure = store.Publish(Payload("long"), GenerateUuidV4(), now + 1h, {}, origin);
        ASSERT_TRUE(std::holds_alternative<BlobFailure>(failure));
        EXPECT_EQ(store.Snapshot().objects, 0U);
        EXPECT_EQ(store.Snapshot().storage.usedBytes, 0U);
        store.CancelTask(origin.taskId);
        store.Sweep(now + 2h);
    }
    const auto published = store.Publish(Payload("abc"), GenerateUuidV4(), now + 1h, {}, origin);
    ASSERT_TRUE(std::holds_alternative<DataReference>(published));
    const auto reference = std::get<DataReference>(published);
    const auto rejected = store.Publish(execution_contract::ExecutionPayload(reference), GenerateUuidV4(), now + 1h);
    ASSERT_TRUE(std::holds_alternative<BlobFailure>(rejected));
    EXPECT_EQ(std::get<BlobFailure>(rejected).code, BlobCode::kInvalidArgument);
    auto acquired = store.Acquire(reference, now + 2h);
    ASSERT_TRUE(std::holds_alternative<std::string>(acquired));
    EXPECT_TRUE(std::holds_alternative<DataFailure>(store.Acquire(reference, now + 2h)));
    EXPECT_TRUE(store.Release(reference, std::get<std::string>(acquired)));
    acquired = store.Acquire(reference, now + 2h);
    ASSERT_TRUE(std::holds_alternative<std::string>(acquired));
    store.CancelTask(origin.taskId);
    store.Sweep(now + 3h);
    EXPECT_EQ(store.Snapshot().objects, 0U);
    EXPECT_EQ(store.Snapshot().leases, 0U);
    EXPECT_EQ(store.Snapshot().storage.usedBytes, 0U);
}

TEST_F(ProducerDataStoreTest, TaskIndexRetainsLeasesAfterSourceExpiryAndRootCancellationIsIsolated)
{
    ProducerDataStore store(GenerateUuidV4(), Options());
    const auto now = std::chrono::steady_clock::now();
    const auto node = GenerateUuidV4();
    const DataOrigin first{GenerateUuidV4(), GenerateUuidV4()};
    const DataOrigin sibling{first.rootTaskId, GenerateUuidV4()};
    const DataOrigin foreign{GenerateUuidV4(), GenerateUuidV4()};
    auto lifetime = std::make_shared<int>(1);
    const std::weak_ptr<int> retained = lifetime;
    auto publish = [&](const std::string& bytes, const DataOrigin& origin, std::chrono::steady_clock::time_point expiry
                   ) { return store.Publish(Payload(bytes), node, expiry, lifetime, origin); };
    const auto firstResult = publish("first", first, now + 1h);
    const auto secondResult = publish("second", first, now + 1h);
    const auto siblingResult = publish("sibling", sibling, now + 3h);
    const auto foreignResult = publish("foreign", foreign, now + 3h);
    lifetime.reset();
    ASSERT_TRUE(std::holds_alternative<DataReference>(firstResult));
    ASSERT_TRUE(std::holds_alternative<DataReference>(secondResult));
    ASSERT_TRUE(std::holds_alternative<DataReference>(siblingResult));
    ASSERT_TRUE(std::holds_alternative<DataReference>(foreignResult));
    const auto firstReference = std::get<DataReference>(firstResult);
    const auto secondReference = std::get<DataReference>(secondResult);
    const auto siblingReference = std::get<DataReference>(siblingResult);
    const auto foreignReference = std::get<DataReference>(foreignResult);
    const auto firstLease = store.Acquire(firstReference, now + 2h);
    const auto repeatedLease = store.Acquire(firstReference, now + 2h);
    const auto secondLease = store.Acquire(secondReference, now + 2h);
    const auto siblingLease = store.Acquire(siblingReference, now + 4h);
    const auto foreignLease = store.Acquire(foreignReference, now + 4h);
    ASSERT_TRUE(std::holds_alternative<std::string>(firstLease));
    ASSERT_TRUE(std::holds_alternative<std::string>(repeatedLease));
    ASSERT_TRUE(std::holds_alternative<std::string>(secondLease));
    ASSERT_TRUE(std::holds_alternative<std::string>(siblingLease));
    ASSERT_TRUE(std::holds_alternative<std::string>(foreignLease));
    auto borrowed = store.Borrow(firstReference, std::get<std::string>(firstLease));
    ASSERT_TRUE(borrowed);
    EXPECT_TRUE(store.ReleaseSource(firstReference));
    store.Sweep(now + 1h);
    EXPECT_EQ(store.Snapshot().objects, 2U);
    EXPECT_EQ(store.Snapshot().leases, 5U);
    store.CancelTask(first.taskId);
    EXPECT_EQ(store.Snapshot().leases, 2U);
    EXPECT_FALSE(store.Borrow(firstReference, std::get<std::string>(repeatedLease)));
    EXPECT_FALSE(store.Borrow(secondReference, std::get<std::string>(secondLease)));
    store.CancelRoot(first.rootTaskId);
    EXPECT_FALSE(store.Describe(siblingReference));
    EXPECT_FALSE(store.Borrow(siblingReference, std::get<std::string>(siblingLease)));
    EXPECT_TRUE(store.Describe(foreignReference));
    EXPECT_TRUE(store.Borrow(foreignReference, std::get<std::string>(foreignLease)));
    store.CancelRoot(foreign.rootTaskId);
    store.CancelTask(first.taskId);
    store.Sweep(now + 5h);
    EXPECT_EQ(store.Snapshot().storage.usedBytes, firstReference.length);
    EXPECT_FALSE(retained.expired());
    std::string bytes(firstReference.length, '\0');
    std::size_t read = 0;
    std::string error;
    EXPECT_TRUE(borrowed->Read(0, bytes.data(), bytes.size(), read, error)) << error;
    EXPECT_EQ(bytes, "first");
    borrowed.reset();
    EXPECT_TRUE(retained.expired());
    EXPECT_EQ(store.Snapshot().storage.usedBytes, 0U);
}

TEST_F(ProducerDataStoreTest, LogicalExpiryRejectsAccessWhileBackgroundCleanupIsBlocked)
{
    ProducerDataStore store(GenerateUuidV4(), Options());
    CleanupGate gate;
    const auto now = std::chrono::steady_clock::now();
    const auto publicationExpiry = now + 250ms;
    const auto leaseExpiry = now + 400ms;
    const auto blocker = store.Publish(Payload("block"), GenerateUuidV4(), now + 100ms, gate.KeepAlive());
    ASSERT_TRUE(std::holds_alternative<DataReference>(blocker));
    const auto published = store.Publish(Payload("target"), GenerateUuidV4(), publicationExpiry);
    ASSERT_TRUE(std::holds_alternative<DataReference>(published));
    const auto reference = std::get<DataReference>(published);
    const auto acquired = store.Acquire(reference, leaseExpiry);
    ASSERT_TRUE(std::holds_alternative<std::string>(acquired));
    const auto leaseId = std::get<std::string>(acquired);
    ASSERT_TRUE(gate.WaitEntered());
    std::this_thread::sleep_until(publicationExpiry + 10ms);
    EXPECT_FALSE(store.Describe(reference));
    EXPECT_EQ(store.Snapshot().objects, 1U);
    auto borrowed = store.Borrow(reference, leaseId);
    ASSERT_TRUE(borrowed);
    std::this_thread::sleep_until(leaseExpiry + 10ms);
    EXPECT_FALSE(store.Borrow(reference, leaseId));
    EXPECT_EQ(store.Snapshot().leases, 0U);
    EXPECT_EQ(store.Snapshot().objects, 1U);
    EXPECT_TRUE(std::holds_alternative<DataFailure>(store.Acquire(reference, leaseExpiry + 1s)));
    EXPECT_EQ(store.Snapshot().objects, 0U);
    std::string bytes(reference.length, '\0');
    std::size_t read = 0;
    std::string error;
    EXPECT_TRUE(borrowed->Read(0, bytes.data(), bytes.size(), read, error)) << error;
    EXPECT_EQ(bytes, "target");
    borrowed.reset();
    gate.Release();
}
}  // namespace
}  // namespace dcp::data
