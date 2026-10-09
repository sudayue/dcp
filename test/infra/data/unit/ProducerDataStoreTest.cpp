#include <atomic>
#include <chrono>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "infra/data/DataDigest.h"
#include "infra/data/DataOptions.h"
#include "infra/data/ProducerDataStore.h"
#include "infra/identity/Uuid.h"

namespace dcp::data {
namespace {
using namespace std::chrono_literals;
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
    auto published = store.Publish(Payload(bytes), GenerateUuidV4(), DataTimePoint::clock::now() + 2s);
    ASSERT_TRUE(std::holds_alternative<DataReference>(published));
    const auto reference = std::get<DataReference>(published);
    EXPECT_EQ(reference.length, bytes.size());
    EXPECT_EQ(reference.sha256, DataDigest::Sha256(bytes));
    EXPECT_TRUE(store.Describe(reference));
    const auto acquired = store.Acquire(reference, DataTimePoint::clock::now() + 1s);
    ASSERT_TRUE(std::holds_alternative<std::string>(acquired));
    const auto id = std::get<std::string>(acquired);
    auto borrowed = store.Borrow(reference, id);
    ASSERT_TRUE(borrowed);
    EXPECT_TRUE(store.ReleaseSource(reference));
    EXPECT_FALSE(store.Describe(reference));
    EXPECT_TRUE(std::holds_alternative<BlobFailure>(store.Acquire(reference, DataTimePoint::clock::now() + 1s)));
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
TEST_F(ProducerDataStoreTest, RejectsChangedLengthDigestSchemaAndProcess)
{
    ProducerDataStore store(GenerateUuidV4(), Options());
    const auto published = store.Publish(Payload("abc"), GenerateUuidV4(), DataTimePoint::clock::now() + 2s);
    ASSERT_TRUE(std::holds_alternative<DataReference>(published));
    const auto reference = std::get<DataReference>(published);
    auto altered = reference;
    altered.length = 1;
    EXPECT_FALSE(store.Describe(altered));
    altered = reference;
    altered.sha256.assign(64, 'a');
    EXPECT_FALSE(store.Describe(altered));
    altered = reference;
    altered.schemaVersion = 2;
    EXPECT_FALSE(store.Describe(altered));
    altered = reference;
    altered.producerInstanceId = GenerateUuidV4();
    EXPECT_TRUE(std::holds_alternative<BlobFailure>(store.Acquire(altered, DataTimePoint::clock::now() + 1s)));
    altered = reference;
    altered.nodeInstanceId = GenerateUuidV4();
    EXPECT_FALSE(store.Describe(altered));
    EXPECT_EQ(DataDigest::Sha256("abc"), "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
}
TEST_F(ProducerDataStoreTest, CloseAndExpiryKeepPhysicalResourcesUntilBorrowEnds)
{
    auto store = std::make_unique<ProducerDataStore>(GenerateUuidV4(), Options());
    const auto deadline = DataTimePoint::clock::now() + 1s;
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
    EXPECT_TRUE(std::holds_alternative<BlobFailure>(store->Acquire(reference, deadline + 1s)));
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
    execution_contract::TaskScope scope;
    scope.rootTaskId = GenerateUuidV4();
    scope.taskId = scope.rootTaskId;
    scope.scopeId = GenerateUuidV4();
    scope.pluginInstanceId = GenerateUuidV4();
    const auto publicationExpiry = DataTimePoint::clock::now() + 200ms;
    auto published = store.Publish(Payload("queue"), GenerateUuidV4(), publicationExpiry, {}, scope);
    ASSERT_TRUE(std::holds_alternative<DataReference>(published));
    const auto reference = std::get<DataReference>(published);
    auto acquired = store.Acquire(reference, publicationExpiry + 1s);
    ASSERT_TRUE(std::holds_alternative<std::string>(acquired));
    const auto leaseId = std::get<std::string>(acquired);
    auto old = scope;
    old.pluginInstanceId = GenerateUuidV4();
    store.CancelScope(old);
    EXPECT_TRUE(store.Describe(reference));
    store.Sweep(publicationExpiry + 1ms);
    auto borrowed = store.Borrow(reference, leaseId);
    ASSERT_TRUE(borrowed);
    EXPECT_FALSE(store.Describe(reference));
    store.CancelScope(scope);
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
    std::string error;
    EXPECT_FALSE(store.Publish(
        "truncated", 8,
        [](std::size_t, char*, std::size_t, std::size_t& read, std::string&) {
            read = 0;
            return true;
        },
        error
    ));
    EXPECT_EQ(store.UsedBytes(), 0U);
    EXPECT_TRUE(std::holds_alternative<BlobFailure>(store.Acquire("truncated")));
    ASSERT_FALSE(store.Reserve("digest", 8));
    EXPECT_FALSE(store.Publish(
        "digest", 8,
        [](std::size_t, char* buffer, std::size_t length, std::size_t& read, std::string&) {
            std::fill_n(buffer, length, 'a');
            read = length;
            return true;
        },
        error, std::string(64, 'a')
    ));
    EXPECT_EQ(store.UsedBytes(), 0U);
    EXPECT_EQ(store.EntryCount(), 0U);
}
}  // namespace
}  // namespace dcp::data
