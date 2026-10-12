#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include <gtest/gtest.h>

#include "infra/identity/Uuid.h"
#include "payload/Payload.h"

namespace dcp::payload {
namespace {
constexpr std::string_view kAbcSha256 = "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad";

class PayloadTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_directory = std::filesystem::temp_directory_path() / ("dcp-payload-" + GenerateUuidV4());
        FileStoreOptions options;
        options.directory = m_directory;
        options.maxTotalBytes = 4 * kChunkBytes;
        options.maxResultBytes = 2 * kChunkBytes;
        options.minFreeBytes = 0;
        options.maxDownloads = 2;
        m_store = std::make_unique<FileStore>(options);
    }
    void TearDown() override
    {
        m_store.reset();
        std::filesystem::remove_all(m_directory);
    }
    FileWriter Begin(std::string id, std::size_t length, std::string_view digest = {})
    {
        EXPECT_FALSE(m_store->Reserve(id, std::max<std::size_t>(length, 1)));
        auto begun = m_store->BeginWrite(id, length, digest);
        EXPECT_TRUE(std::holds_alternative<FileWriter>(begun));
        return std::get<FileWriter>(std::move(begun));
    }
    FileLease Acquire(const std::string& id)
    {
        auto acquired = m_store->Acquire(id);
        EXPECT_TRUE(std::holds_alternative<FileLease>(acquired));
        return std::get<FileLease>(std::move(acquired));
    }
    std::filesystem::path m_directory;
    std::unique_ptr<FileStore> m_store;
};

TEST_F(PayloadTest, IncrementalCommitIsInvisibleUntilComplete)
{
    auto writer = Begin("input", 3, kAbcSha256);
    EXPECT_FALSE(writer.Write("a"));
    EXPECT_EQ(std::get<FileFailure>(m_store->Acquire("input")).code, FileCode::kNotReady);
    EXPECT_FALSE(writer.Write("bc"));
    auto committed = writer.Commit();
    ASSERT_TRUE(std::holds_alternative<FilePublication>(committed));
    EXPECT_EQ(std::get<FilePublication>(committed).sha256, kAbcSha256);
    EXPECT_EQ(m_store->Snapshot().reservedBytes, 0U);
    Payload payload(PayloadSchema{}, Acquire("input"));
    EXPECT_FALSE(payload.IsMemory());
    EXPECT_EQ(std::get<std::string>(std::move(payload).TakeBytes(3)), "abc");
    EXPECT_EQ(std::get<FileFailure>(writer.Commit()).code, FileCode::kNotReady);
}

TEST_F(PayloadTest, AbandonedWriteReturnsCapacityAndLeavesNoFile)
{
    {
        auto writer = Begin("input", 100);
        EXPECT_FALSE(writer.Write("partial"));
        EXPECT_EQ(m_store->UsedBytes(), 100U);
    }
    EXPECT_EQ(m_store->UsedBytes(), 0U);
    EXPECT_EQ(m_store->EntryCount(), 0U);
    for (const auto& entry : std::filesystem::directory_iterator(m_directory)) {
        EXPECT_NE(entry.path().extension(), ".tmp");
        EXPECT_NE(entry.path().extension(), ".bin");
    }
}

TEST_F(PayloadTest, ShortCommitAndHashMismatchNeverPublish)
{
    {
        auto shortWriter = Begin("short", 3);
        ASSERT_FALSE(shortWriter.Write("a"));
        EXPECT_EQ(std::get<FileFailure>(shortWriter.Commit()).code, FileCode::kInvalidArgument);
        EXPECT_EQ(std::get<FileFailure>(m_store->Acquire("short")).code, FileCode::kNotFound);
    }
    {
        auto badHash = Begin("bad", 3, std::string(64, '0'));
        ASSERT_FALSE(badHash.Write("abc"));
        EXPECT_EQ(std::get<FileFailure>(badHash.Commit()).code, FileCode::kInvalidArgument);
        EXPECT_EQ(std::get<FileFailure>(m_store->Acquire("bad")).code, FileCode::kNotFound);
    }
    EXPECT_EQ(m_store->UsedBytes(), 0U);
}

TEST_F(PayloadTest, OversizedBlockAndTotalLengthAbortWrite)
{
    {
        auto writer = Begin("block", kChunkBytes + 1);
        ASSERT_TRUE(writer.Write(std::string(kChunkBytes + 1, 'x')));
        EXPECT_TRUE(std::holds_alternative<FileFailure>(writer.Commit()));
    }
    {
        auto writer = Begin("length", 3);
        ASSERT_TRUE(writer.Write("abcd"));
        EXPECT_EQ(std::get<FileFailure>(m_store->Acquire("length")).code, FileCode::kNotFound);
    }
    EXPECT_EQ(m_store->UsedBytes(), 0U);
}

TEST_F(PayloadTest, RevokedWriterCannotPublishOrEraseReplacement)
{
    {
        auto old = Begin("same", 3);
        ASSERT_FALSE(old.Write("abc"));
        ASSERT_TRUE(m_store->Release("same"));
        auto replacement = Begin("same", 3);
        ASSERT_FALSE(replacement.Write("new"));
        ASSERT_TRUE(std::holds_alternative<FilePublication>(replacement.Commit()));
        EXPECT_EQ(std::get<FileFailure>(old.Commit()).code, FileCode::kNotReady);
    }
    Payload payload(PayloadSchema{}, Acquire("same"));
    EXPECT_EQ(std::get<std::string>(std::move(payload).TakeBytes(3)), "new");
}

TEST_F(PayloadTest, SecondWriterDoesNotRevokeFirst)
{
    auto writer = Begin("same", 3);
    EXPECT_EQ(std::get<FileFailure>(m_store->BeginWrite("same", 3)).code, FileCode::kNotReady);
    ASSERT_FALSE(writer.Write("abc"));
    ASSERT_TRUE(std::holds_alternative<FilePublication>(writer.Commit()));
}

TEST_F(PayloadTest, InputReadOwnershipSurvivesLogicalReleaseAndStoreDestruction)
{
    std::optional<Payload> payload;
    {
        auto writer = Begin("result", 3);
        ASSERT_FALSE(writer.Write("abc"));
        ASSERT_TRUE(std::holds_alternative<FilePublication>(writer.Commit()));
        payload.emplace(PayloadSchema{}, Acquire("result"));
    }
    ASSERT_TRUE(m_store->Release("result"));
    EXPECT_EQ(m_store->UsedBytes(), 3U);
    m_store.reset();
    std::array<char, 3> bytes{};
    std::size_t count = 0;
    std::string error;
    ASSERT_TRUE(payload->Read(0, bytes.data(), bytes.size(), count, error)) << error;
    EXPECT_EQ(std::string(bytes.data(), count), "abc");
    payload.reset();
    FileStoreOptions options;
    options.directory = m_directory;
    EXPECT_NO_THROW(FileStore reopened(options));
}

TEST_F(PayloadTest, WriterCanOutliveStoreAndRollback)
{
    {
        auto writer = Begin("input", 3);
        m_store.reset();
        EXPECT_FALSE(writer.Write("a"));
    }
    FileStoreOptions options;
    options.directory = m_directory;
    EXPECT_NO_THROW(FileStore reopened(options));
}

TEST_F(PayloadTest, GenerationCleanupSkipsActiveLeasesUnmanagedDirectoriesAndSymlinks)
{
    const auto stale = m_directory / GenerateUuidV4();
    const auto unmanaged = m_directory / GenerateUuidV4();
    const auto managedName = "Result-" + GenerateUuidV4() + ".bin";
    std::filesystem::create_directory(stale);
    std::filesystem::create_directory(unmanaged);
    std::ofstream(stale / ".DcpResultOwner");
    std::ofstream(stale / managedName) << "旧代次";
    std::ofstream(stale / "keep.txt") << "普通文件";
    std::ofstream(unmanaged / managedName) << "非受管目录";

    FileStoreOptions activeOptions;
    activeOptions.directory = m_directory / GenerateUuidV4();
    activeOptions.minFreeBytes = 0;
    auto active = std::make_unique<FileStore>(activeOptions);
    ASSERT_FALSE(active->Reserve("active", 3));
    {
        auto writer = std::get<FileWriter>(active->BeginWrite("active", 3));
        ASSERT_FALSE(writer.Write("abc"));
        ASSERT_TRUE(std::holds_alternative<FilePublication>(writer.Commit()));
    }
    std::optional<FileLease> lease(std::get<FileLease>(active->Acquire("active")));
    std::ofstream(activeOptions.directory / managedName) << "活动代次";
    active.reset();
    const auto linked = m_directory / GenerateUuidV4();
    std::filesystem::create_directory_symlink(stale, linked);

    FileStoreOptions nextOptions;
    nextOptions.directory = m_directory / GenerateUuidV4();
    nextOptions.cleanupInactiveGenerations = true;
    FileStore next(nextOptions);
    EXPECT_FALSE(std::filesystem::exists(stale / managedName));
    EXPECT_TRUE(std::filesystem::exists(stale / "keep.txt"));
    EXPECT_TRUE(std::filesystem::exists(unmanaged / managedName));
    EXPECT_TRUE(std::filesystem::is_symlink(linked));
    EXPECT_TRUE(std::filesystem::exists(activeOptions.directory / managedName));
    std::array<char, 3> bytes{};
    std::size_t read = 0;
    std::string error;
    ASSERT_TRUE(lease->Read(0, bytes.data(), bytes.size(), read, error)) << error;
    EXPECT_EQ(std::string(bytes.data(), read), "abc");
    lease.reset();
    nextOptions.directory = m_directory / GenerateUuidV4();
    FileStore subsequent(nextOptions);
    EXPECT_FALSE(std::filesystem::exists(activeOptions.directory / managedName));
}

TEST_F(PayloadTest, FileReadRequiresBudgetAndSupportsBoundaries)
{
    auto writer = Begin("input", 3);
    ASSERT_FALSE(writer.Write("abc"));
    ASSERT_TRUE(std::holds_alternative<FilePublication>(writer.Commit()));
    Payload payload(PayloadSchema{}, Acquire("input"));
    EXPECT_EQ(std::get<FileFailure>(std::move(payload).TakeBytes(2)).code, FileCode::kCapacity);
    std::array<char, 4> bytes{};
    std::size_t count = 0;
    std::string error;
    EXPECT_TRUE(payload.Read(3, bytes.data(), bytes.size(), count, error));
    EXPECT_EQ(count, 0U);
    EXPECT_FALSE(payload.Read(4, bytes.data(), bytes.size(), count, error));
    EXPECT_EQ(std::get<std::string>(std::move(payload).TakeBytes(3)), "abc");
}

TEST_F(PayloadTest, EmptyInputAndMultiChunkInputCommit)
{
    auto empty = Begin("empty", 0);
    ASSERT_TRUE(std::holds_alternative<FilePublication>(empty.Commit()));
    Payload emptyPayload(PayloadSchema{}, Acquire("empty"));
    EXPECT_EQ(std::get<std::string>(std::move(emptyPayload).TakeBytes(0)), "");
    auto writer = Begin("many", kChunkBytes + 1);
    ASSERT_FALSE(writer.Write(std::string(kChunkBytes, 'x')));
    ASSERT_FALSE(writer.Write("y"));
    ASSERT_TRUE(std::holds_alternative<FilePublication>(writer.Commit()));
    Payload payload(PayloadSchema{}, Acquire("many"));
    auto bytes = std::get<std::string>(std::move(payload).TakeBytes(kChunkBytes + 1));
    EXPECT_EQ(bytes.size(), kChunkBytes + 1);
    EXPECT_EQ(bytes.back(), 'y');
}

TEST_F(PayloadTest, PullPublicationUsesSameLengthAndRollbackRules)
{
    ASSERT_FALSE(m_store->Reserve("pull", 3));
    auto published = m_store->Publish("pull", "abc");
    ASSERT_TRUE(std::holds_alternative<FilePublication>(published));
    EXPECT_EQ(std::get<FilePublication>(published).sha256, kAbcSha256);
    ASSERT_FALSE(m_store->Reserve("short", 3));
    auto failed = m_store->Publish("short", 3, [](std::size_t, char*, std::size_t, std::size_t& count, std::string&) {
        count = 0;
        return true;
    });
    EXPECT_TRUE(std::holds_alternative<FileFailure>(failed));
    EXPECT_EQ(m_store->UsedBytes(), 3U);
}

TEST_F(PayloadTest, MemoryPayloadMovesBytesAndKeepsSchema)
{
    PayloadSchema schema{"test.input", 1, execution_contract::PayloadEncoding::kJson};
    Payload payload(schema, "abc");
    EXPECT_TRUE(payload.IsMemory());
    EXPECT_EQ(payload.Schema(), schema);
    EXPECT_EQ(std::get<std::string>(std::move(payload).TakeBytes(3)), "abc");
    EXPECT_EQ(payload.ByteSize(), 0U);
}

TEST_F(PayloadTest, ReceiverChoosesMemoryAtThresholdAndFileAboveThreshold)
{
    const std::array<std::size_t, 3> lengths{0, kInlineBytes, kInlineBytes + 1};
    for (const auto length : lengths) {
        auto begun = PayloadReceiver::Begin(PayloadSchema{}, length, kChunkBytes, *m_store);
        ASSERT_TRUE(std::holds_alternative<PayloadReceiver>(begun));
        auto receiver = std::get<PayloadReceiver>(std::move(begun));
        ASSERT_FALSE(receiver.Write(std::string(length, 'x')));
        auto finished = receiver.Finish();
        ASSERT_TRUE(std::holds_alternative<Payload>(finished));
        auto& payload = std::get<Payload>(finished);
        EXPECT_EQ(payload.IsMemory(), length <= kInlineBytes);
        EXPECT_EQ(payload.ByteSize(), length);
        EXPECT_EQ(m_store->EntryCount(), 0U);
        EXPECT_EQ(std::get<std::string>(std::move(payload).TakeBytes(kChunkBytes)), std::string(length, 'x'));
        EXPECT_EQ(std::get<FileFailure>(receiver.Finish()).code, FileCode::kNotReady);
    }
    EXPECT_EQ(m_store->UsedBytes(), 0U);
}

TEST_F(PayloadTest, ReceiverRejectsBudgetShortInputAndIncorrectHash)
{
    auto oversized = PayloadReceiver::Begin(PayloadSchema{}, 4, 3, *m_store);
    EXPECT_EQ(std::get<FileFailure>(oversized).code, FileCode::kCapacity);
    auto begun = PayloadReceiver::Begin(PayloadSchema{}, 3, 3, *m_store, kAbcSha256);
    auto receiver = std::get<PayloadReceiver>(std::move(begun));
    ASSERT_FALSE(receiver.Write("bad"));
    EXPECT_TRUE(std::holds_alternative<FileFailure>(receiver.Finish()));
    auto shortInput = PayloadReceiver::Begin(PayloadSchema{}, kInlineBytes + 1, kChunkBytes, *m_store);
    auto shortReceiver = std::get<PayloadReceiver>(std::move(shortInput));
    ASSERT_FALSE(shortReceiver.Write("partial"));
    EXPECT_TRUE(std::holds_alternative<FileFailure>(shortReceiver.Finish()));
    EXPECT_EQ(m_store->UsedBytes(), 0U);
}

TEST_F(PayloadTest, CachedInputsDoNotConsumeDownloadPermits)
{
    std::vector<Payload> inputs;
    for (int index = 0; index < 5; ++index) {
        auto begun = PayloadReceiver::Begin(PayloadSchema{}, kInlineBytes + 1, kChunkBytes, *m_store);
        auto receiver = std::get<PayloadReceiver>(std::move(begun));
        ASSERT_FALSE(receiver.Write(std::string(kInlineBytes + 1, 'x')));
        auto result = receiver.Finish();
        ASSERT_TRUE(std::holds_alternative<Payload>(result));
        inputs.push_back(std::get<Payload>(std::move(result)));
    }
    EXPECT_EQ(m_store->Snapshot().activeDownloads, 0U);
    EXPECT_EQ(m_store->UsedBytes(), 5 * (kInlineBytes + 1));
    inputs.clear();
    EXPECT_EQ(m_store->UsedBytes(), 0U);
}

TEST_F(PayloadTest, ReceiverRetainsCompleteFileAfterStoreDestruction)
{
    auto begun = PayloadReceiver::Begin(PayloadSchema{}, kInlineBytes + 1, kChunkBytes, *m_store);
    auto receiver = std::get<PayloadReceiver>(std::move(begun));
    m_store.reset();
    ASSERT_FALSE(receiver.Write(std::string(kInlineBytes + 1, 'x')));
    auto result = receiver.Finish();
    ASSERT_TRUE(std::holds_alternative<Payload>(result));
    auto& payload = std::get<Payload>(result);
    EXPECT_EQ(std::get<std::string>(std::move(payload).TakeBytes(kChunkBytes)), std::string(kInlineBytes + 1, 'x'));
}
}  // namespace
}  // namespace dcp::payload
