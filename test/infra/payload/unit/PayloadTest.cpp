#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <fcntl.h>
#include <gtest/gtest.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <unistd.h>

#include "infra/identity/Uuid.h"
#include "infra/payload/Payload.h"

namespace dcp::payload {
namespace {
constexpr std::size_t kSampleBytes = 64 * 1024;

void RejectEntropySources()
{
    std::vector<sock_filter> filter{
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, nr)),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_getrandom, 0, 1),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EIO),
    };
    const auto rejectOpen = [&](std::uint32_t number) {
        filter.push_back(BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, number, 0, 1));
        filter.push_back(BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EIO));
    };
#ifdef SYS_open
    rejectOpen(SYS_open);
#endif
#ifdef SYS_openat2
    rejectOpen(SYS_openat2);
#endif
    // 禁止设备路径打开，保留已持有缓存目录 FD 的相对 I/O 以及目录枚举。
    const std::array<sock_filter, 7> directoryRelativeIo{{
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_openat, 0, 5),
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, args)),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, static_cast<std::uint32_t>(AT_FDCWD), 0, 3),
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, args) + 2 * sizeof(std::uint64_t)),
        BPF_JUMP(BPF_JMP | BPF_JSET | BPF_K, O_DIRECTORY, 1, 0),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EIO),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
    }};
    filter.insert(filter.end(), directoryRelativeIo.begin(), directoryRelativeIo.end());
    sock_fprog program{static_cast<unsigned short>(filter.size()), filter.data()};
    if (::prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0 || ::prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &program) != 0) {
        ::_exit(2);
    }
}

class PayloadTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_directory = std::filesystem::temp_directory_path() / ("dcp-payload-" + GenerateUuidV4());
        storage::FileStoreOptions options;
        options.directory = m_directory;
        options.maxTotalSize = 4 * kChunkBytes;
        options.maxFileSize = 2 * kChunkBytes;
        options.minFreeSize = 0;
        m_store = std::make_unique<storage::FileStore>(options);
    }
    void TearDown() override
    {
        m_store.reset();
        std::filesystem::remove_all(m_directory);
    }
    storage::FileWriter Begin(std::string id, std::size_t length)
    {
        EXPECT_FALSE(m_store->Reserve(id, std::max<std::size_t>(length, 1)));
        auto begun = m_store->BeginWrite(id, length);
        EXPECT_TRUE(std::holds_alternative<storage::FileWriter>(begun));
        return std::get<storage::FileWriter>(std::move(begun));
    }
    storage::FileLease Take(storage::FileWriter& writer)
    {
        auto acquired = writer.TakeFile();
        EXPECT_TRUE(std::holds_alternative<storage::FileLease>(acquired));
        return std::get<storage::FileLease>(std::move(acquired));
    }
    void VerifyWarmStorage(bool receivePayload)
    {
        // 预热后系统熵不可用不应使运行期文件身份变成新的业务失败。
        static_cast<void>(GenerateUuidV4());
        RejectEntropySources();
        try {
            if (receivePayload) {
                auto begun =
                    PayloadReceiver::Begin(kSampleBytes + 1, kChunkBytes, *m_store, {}, PayloadResidence::kCold);
                auto* receiver = std::get_if<PayloadReceiver>(&begun);
                if (!receiver || receiver->Write(std::string(kSampleBytes + 1, 'x'))) {
                    ::_exit(3);
                }
                auto finished = receiver->Finish();
                auto* payload = std::get_if<Payload>(&finished);
                if (!payload) {
                    ::_exit(4);
                }
                auto bytes = std::move(*payload).TakeBytes(kChunkBytes);
                const auto* contents = std::get_if<std::string>(&bytes);
                if (!contents || *contents != std::string(kSampleBytes + 1, 'x')) {
                    ::_exit(5);
                }
            } else {
                if (m_store->Reserve("warm-generator", 1024)) {
                    ::_exit(3);
                }
                auto begun = m_store->BeginWrite("warm-generator", 3);
                auto* writer = std::get_if<storage::FileWriter>(&begun);
                if (!writer || writer->Write("abc") ||
                    !std::holds_alternative<storage::FilePublication>(writer->Commit())) {
                    ::_exit(4);
                }
                auto acquired = writer->TakeFile();
                auto* lease = std::get_if<storage::FileLease>(&acquired);
                std::array<char, 3> bytes{};
                std::size_t count = 0;
                std::string error;
                if (!lease || !lease->Read(0, bytes.data(), bytes.size(), count, error) || count != bytes.size() ||
                    std::string(bytes.data(), count) != "abc") {
                    ::_exit(5);
                }
            }
            const auto snapshot = m_store->Snapshot();
            if (snapshot.entries != 0 || snapshot.usedSize != 0 || snapshot.reservedSize != 0 ||
                snapshot.activeReaders != 0 || snapshot.cleanupFailures != 0 || snapshot.readFailures != 0) {
                ::_exit(6);
            }
            for (const auto& entry : std::filesystem::directory_iterator(m_directory)) {
                if (entry.path().filename() != ".DcpResultOwner") {
                    ::_exit(7);
                }
            }
            const auto invalid = m_store->Reserve("", 1024);
            if (!invalid || invalid->code != storage::FileCode::kInvalidArgument) {
                ::_exit(8);
            }
            auto oversized = PayloadReceiver::Begin(kSampleBytes + 1, kSampleBytes, *m_store);
            const auto* rejected = std::get_if<storage::FileFailure>(&oversized);
            if (!rejected || rejected->code != storage::FileCode::kCapacity) {
                ::_exit(9);
            }
            auto inlineBody = PayloadReceiver::Begin(0, 0, *m_store);
            if (!std::holds_alternative<PayloadReceiver>(inlineBody)) {
                ::_exit(10);
            }
        } catch (...) {
            ::_exit(11);
        }
        ::_exit(0);
    }
    std::filesystem::path m_directory;
    std::unique_ptr<storage::FileStore> m_store;
};

TEST_F(PayloadTest, IncrementalCommitIsInvisibleUntilComplete)
{
    auto writer = Begin("input", 3);
    EXPECT_FALSE(writer.Write("a"));
    EXPECT_EQ(std::get<storage::FileFailure>(writer.TakeFile()).code, storage::FileCode::kNotReady);
    EXPECT_FALSE(writer.Write("bc"));
    auto committed = writer.Commit();
    ASSERT_TRUE(std::holds_alternative<storage::FilePublication>(committed));
    EXPECT_EQ(std::get<storage::FilePublication>(committed).length, 3U);
    EXPECT_EQ(m_store->Snapshot().reservedSize, 0U);
    Payload payload(Take(writer));
    EXPECT_FALSE(payload.IsMemory());
    EXPECT_EQ(std::get<std::string>(std::move(payload).TakeBytes(3)), "abc");
    EXPECT_EQ(std::get<storage::FileFailure>(writer.Commit()).code, storage::FileCode::kNotReady);
}

TEST_F(PayloadTest, WarmGeneratorKeepsReservationsAvailableWhenEntropySourcesFail)
{
    constexpr bool kReceivePayload = false;
    ASSERT_EXIT(VerifyWarmStorage(kReceivePayload), ::testing::ExitedWithCode(0), "");
}

TEST_F(PayloadTest, WarmGeneratorKeepsFileReceiversAvailableWhenEntropySourcesFail)
{
    constexpr bool kReceivePayload = true;
    ASSERT_EXIT(VerifyWarmStorage(kReceivePayload), ::testing::ExitedWithCode(0), "");
}

TEST_F(PayloadTest, AbandonedWriteReturnsCapacityAndLeavesNoFile)
{
    {
        auto writer = Begin("input", 100);
        EXPECT_FALSE(writer.Write("partial"));
        EXPECT_EQ(m_store->UsedSize(), 100U);
    }
    EXPECT_EQ(m_store->UsedSize(), 0U);
    EXPECT_EQ(m_store->EntryCount(), 0U);
    for (const auto& entry : std::filesystem::directory_iterator(m_directory)) {
        EXPECT_NE(entry.path().extension(), ".tmp");
        EXPECT_NE(entry.path().extension(), ".bin");
    }
}

TEST_F(PayloadTest, ShortCommitNeverPublishes)
{
    {
        auto shortWriter = Begin("short", 3);
        ASSERT_FALSE(shortWriter.Write("a"));
        EXPECT_EQ(std::get<storage::FileFailure>(shortWriter.Commit()).code, storage::FileCode::kInvalidArgument);
        EXPECT_FALSE(m_store->ReservationToken("short"));
    }
    EXPECT_EQ(m_store->UsedSize(), 0U);
}

TEST_F(PayloadTest, OversizedBlockAndTotalLengthAbortWrite)
{
    {
        auto writer = Begin("block", kChunkBytes + 1);
        ASSERT_TRUE(writer.Write(std::string(kChunkBytes + 1, 'x')));
        EXPECT_TRUE(std::holds_alternative<storage::FileFailure>(writer.Commit()));
    }
    {
        auto writer = Begin("length", 3);
        ASSERT_TRUE(writer.Write("abcd"));
        EXPECT_FALSE(m_store->ReservationToken("length"));
    }
    EXPECT_EQ(m_store->UsedSize(), 0U);
}

TEST_F(PayloadTest, DamagedFileCommitReportsLengthMismatchAndRollsBack)
{
    for (const bool replaceTemporary : {false, true}) {
        SCOPED_TRACE(replaceTemporary ? "替换临时名称" : "截短原文件");
        {
            auto writer = Begin("damaged", 3);
            ASSERT_FALSE(writer.Write("abc"));
            std::filesystem::path temporary;
            for (const auto& entry : std::filesystem::directory_iterator(m_directory)) {
                if (entry.path().extension() == ".tmp") {
                    temporary = entry.path();
                }
            }
            ASSERT_FALSE(temporary.empty());
            if (replaceTemporary) {
                ASSERT_TRUE(std::filesystem::remove(temporary));
                std::ofstream(temporary, std::ios::binary) << "ab";
            } else {
                std::filesystem::resize_file(temporary, 2);
            }
            errno = 0;
            const auto committed = writer.Commit();
            ASSERT_TRUE(std::holds_alternative<storage::FileFailure>(committed));
            const auto& failure = std::get<storage::FileFailure>(committed);
            EXPECT_EQ(failure.code, storage::FileCode::kStorageError);
            EXPECT_EQ(failure.message, replaceTemporary ? "已提交载荷长度与声明不一致" : "载荷长度与声明不一致");
            EXPECT_FALSE(m_store->ReservationToken("damaged"));
        }
        EXPECT_EQ(m_store->UsedSize(), 0U);
        EXPECT_EQ(m_store->EntryCount(), 0U);
        for (const auto& entry : std::filesystem::directory_iterator(m_directory)) {
            EXPECT_NE(entry.path().extension(), ".tmp");
            EXPECT_NE(entry.path().extension(), ".bin");
        }
    }
}

TEST_F(PayloadTest, RevokedWriterCannotPublishOrEraseReplacement)
{
    std::optional<Payload> payload;
    {
        auto old = Begin("same", 3);
        ASSERT_FALSE(old.Write("abc"));
        ASSERT_TRUE(m_store->Release("same"));
        auto replacement = Begin("same", 3);
        ASSERT_FALSE(replacement.Write("new"));
        ASSERT_TRUE(std::holds_alternative<storage::FilePublication>(replacement.Commit()));
        EXPECT_EQ(std::get<storage::FileFailure>(old.Commit()).code, storage::FileCode::kNotReady);
        payload.emplace(Take(replacement));
    }
    EXPECT_EQ(std::get<std::string>(std::move(*payload).TakeBytes(3)), "new");
}

TEST_F(PayloadTest, SecondWriterDoesNotRevokeFirst)
{
    auto writer = Begin("same", 3);
    EXPECT_EQ(std::get<storage::FileFailure>(m_store->BeginWrite("same", 3)).code, storage::FileCode::kNotReady);
    ASSERT_FALSE(writer.Write("abc"));
    ASSERT_TRUE(std::holds_alternative<storage::FilePublication>(writer.Commit()));
}

TEST_F(PayloadTest, TransferredInputReadOwnershipSurvivesStoreDestruction)
{
    std::optional<Payload> payload;
    {
        auto writer = Begin("result", 3);
        ASSERT_FALSE(writer.Write("abc"));
        ASSERT_TRUE(std::holds_alternative<storage::FilePublication>(writer.Commit()));
        payload.emplace(Take(writer));
    }
    EXPECT_EQ(m_store->EntryCount(), 0U);
    EXPECT_EQ(m_store->UsedSize(), 3U);
    m_store.reset();
    std::array<char, 3> bytes{};
    std::size_t count = 0;
    std::string error;
    ASSERT_TRUE(payload->Read(0, bytes.data(), bytes.size(), count, error)) << error;
    EXPECT_EQ(std::string(bytes.data(), count), "abc");
    payload.reset();
    storage::FileStoreOptions options;
    options.directory = m_directory;
    EXPECT_NO_THROW(storage::FileStore reopened(options));
}

TEST_F(PayloadTest, WriterCanOutliveStoreAndRollback)
{
    {
        auto writer = Begin("input", 3);
        m_store.reset();
        EXPECT_FALSE(writer.Write("a"));
    }
    storage::FileStoreOptions options;
    options.directory = m_directory;
    EXPECT_NO_THROW(storage::FileStore reopened(options));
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

    storage::FileStoreOptions activeOptions;
    activeOptions.directory = m_directory / GenerateUuidV4();
    activeOptions.minFreeSize = 0;
    auto active = std::make_unique<storage::FileStore>(activeOptions);
    ASSERT_FALSE(active->Reserve("active", 3));
    std::optional<storage::FileLease> lease;
    {
        auto writer = std::get<storage::FileWriter>(active->BeginWrite("active", 3));
        ASSERT_FALSE(writer.Write("abc"));
        ASSERT_TRUE(std::holds_alternative<storage::FilePublication>(writer.Commit()));
        lease.emplace(std::get<storage::FileLease>(writer.TakeFile()));
    }
    std::ofstream(activeOptions.directory / managedName) << "活动代次";
    active.reset();
    const auto linked = m_directory / GenerateUuidV4();
    std::filesystem::create_directory_symlink(stale, linked);

    storage::FileStoreOptions nextOptions;
    nextOptions.directory = m_directory / GenerateUuidV4();
    nextOptions.cleanupInactiveGenerations = true;
    storage::FileStore next(nextOptions);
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
    storage::FileStore subsequent(nextOptions);
    EXPECT_FALSE(std::filesystem::exists(activeOptions.directory / managedName));
    EXPECT_FALSE(std::filesystem::exists(activeOptions.directory));
    EXPECT_TRUE(std::filesystem::exists(stale / "keep.txt"));
}

TEST_F(PayloadTest, FileReadRequiresBudgetAndSupportsBoundaries)
{
    auto writer = Begin("input", 3);
    ASSERT_FALSE(writer.Write("abc"));
    ASSERT_TRUE(std::holds_alternative<storage::FilePublication>(writer.Commit()));
    Payload payload(Take(writer));
    EXPECT_EQ(std::get<storage::FileFailure>(std::move(payload).TakeBytes(2)).code, storage::FileCode::kCapacity);
    std::array<char, 4> bytes{};
    std::size_t count = 0;
    std::string error;
    // TakeBytes 失败按合同保留原载荷，此处验证它仍可按边界读取。
    // NOLINTNEXTLINE(bugprone-use-after-move)
    EXPECT_TRUE(payload.Read(3, bytes.data(), bytes.size(), count, error));
    EXPECT_EQ(count, 0U);
    EXPECT_FALSE(payload.Read(4, bytes.data(), bytes.size(), count, error));
    EXPECT_EQ(std::get<std::string>(std::move(payload).TakeBytes(3)), "abc");
}

TEST_F(PayloadTest, FailedMaterializationKeepsFileLeaseAndAllowsRetry)
{
    auto writer = Begin("input", 3);
    ASSERT_FALSE(writer.Write("abc"));
    ASSERT_TRUE(std::holds_alternative<storage::FilePublication>(writer.Commit()));
    Payload payload(Take(writer));
    EXPECT_EQ(m_store->EntryCount(), 0U);
    std::filesystem::path publishedPath;
    for (const auto& entry : std::filesystem::directory_iterator(m_directory)) {
        if (entry.path().extension() == ".bin") {
            publishedPath = entry.path();
        }
    }
    ASSERT_FALSE(publishedPath.empty());
    std::filesystem::resize_file(publishedPath, 2);
    auto failed = std::move(payload).TakeBytes(3);
    ASSERT_TRUE(std::holds_alternative<storage::FileFailure>(failed));
    EXPECT_EQ(std::get<storage::FileFailure>(failed).code, storage::FileCode::kStorageError);
    // 有意验证消费接口读取失败后仍保留文件载荷，不是访问已转交的对象。
    // NOLINTNEXTLINE(bugprone-use-after-move)
    EXPECT_FALSE(payload.IsMemory());
    EXPECT_EQ(payload.ByteSize(), 3U);
    EXPECT_EQ(m_store->Snapshot().activeReaders, 1U);
    EXPECT_EQ(m_store->UsedSize(), 3U);
    EXPECT_TRUE(std::filesystem::exists(publishedPath));

    // 修复同一文件后可重试；读取失败不能提前释放唯一读取权或交付部分正文。
    std::ofstream(publishedPath, std::ios::binary | std::ios::trunc) << "abc";
    auto retried = std::move(payload).TakeBytes(3);
    ASSERT_TRUE(std::holds_alternative<std::string>(retried));
    EXPECT_EQ(std::get<std::string>(retried), "abc");
    // 成功消费后载荷按合同变为可观察的空内存状态。
    // NOLINTNEXTLINE(bugprone-use-after-move)
    EXPECT_TRUE(payload.IsMemory());
    EXPECT_EQ(payload.ByteSize(), 0U);
    EXPECT_EQ(m_store->Snapshot().activeReaders, 0U);
    EXPECT_EQ(m_store->UsedSize(), 0U);
    EXPECT_FALSE(std::filesystem::exists(publishedPath));
}

TEST_F(PayloadTest, EmptyInputAndMultiChunkInputCommit)
{
    auto empty = Begin("empty", 0);
    ASSERT_TRUE(std::holds_alternative<storage::FilePublication>(empty.Commit()));
    Payload emptyPayload(Take(empty));
    EXPECT_EQ(std::get<std::string>(std::move(emptyPayload).TakeBytes(0)), "");
    auto writer = Begin("many", kChunkBytes + 1);
    ASSERT_FALSE(writer.Write(std::string(kChunkBytes, 'x')));
    ASSERT_FALSE(writer.Write("y"));
    ASSERT_TRUE(std::holds_alternative<storage::FilePublication>(writer.Commit()));
    Payload payload(Take(writer));
    auto bytes = std::get<std::string>(std::move(payload).TakeBytes(kChunkBytes + 1));
    EXPECT_EQ(bytes.size(), kChunkBytes + 1);
    EXPECT_EQ(bytes.back(), 'y');
}

TEST_F(PayloadTest, FailedTransactionPreservesPreviouslyTransferredFile)
{
    auto writer = Begin("complete", 3);
    ASSERT_FALSE(writer.Write("abc"));
    ASSERT_TRUE(std::holds_alternative<storage::FilePublication>(writer.Commit()));
    Payload complete(Take(writer));
    {
        auto incomplete = Begin("short", 3);
        ASSERT_FALSE(incomplete.Write("a"));
        EXPECT_TRUE(std::holds_alternative<storage::FileFailure>(incomplete.Commit()));
    }
    EXPECT_EQ(m_store->UsedSize(), 3U);
    EXPECT_EQ(std::get<std::string>(std::move(complete).TakeBytes(3)), "abc");
}

TEST_F(PayloadTest, TransactionPreservesEmptyMultiChunkBodiesAndReservationToken)
{
    const std::array<std::size_t, 2> lengths{0, kChunkBytes + 17};
    for (const auto length : lengths) {
        SCOPED_TRACE(length);
        std::string bytes(length, char{});
        if (!bytes.empty()) {
            bytes.replace(0, 1, "a");
            bytes.replace(bytes.size() - 1, 1, "z");
        }
        const auto reservedSize = std::max<std::size_t>(1, length);
        ASSERT_FALSE(m_store->Reserve("memory", reservedSize));
        const auto token = m_store->ReservationToken("memory");
        ASSERT_TRUE(token);
        const auto expectedToken = *token;
        auto stale = m_store->BeginWrite("memory", length, "stale-token");
        ASSERT_TRUE(std::holds_alternative<storage::FileFailure>(stale));
        EXPECT_EQ(std::get<storage::FileFailure>(stale).code, storage::FileCode::kNotReady);
        EXPECT_EQ(m_store->UsedSize(), reservedSize);
        EXPECT_EQ(m_store->EntryCount(), 1U);

        auto begun = m_store->BeginWrite("memory", length, expectedToken);
        ASSERT_TRUE(std::holds_alternative<storage::FileWriter>(begun));
        auto& writer = std::get<storage::FileWriter>(begun);
        for (std::size_t offset = 0; offset < length; offset += kChunkBytes) {
            ASSERT_FALSE(writer.Write(std::string_view(bytes).substr(offset, kChunkBytes)));
        }
        auto published = writer.Commit();
        ASSERT_TRUE(std::holds_alternative<storage::FilePublication>(published));
        EXPECT_EQ(std::get<storage::FilePublication>(published).length, length);
        EXPECT_EQ(std::get<storage::FilePublication>(published).token, expectedToken);
        Payload payload(Take(writer));
        EXPECT_FALSE(m_store->Release("memory", expectedToken));
        EXPECT_EQ(std::get<std::string>(std::move(payload).TakeBytes(length)), bytes);
        EXPECT_EQ(m_store->UsedSize(), 0U);
        EXPECT_EQ(m_store->EntryCount(), 0U);
        EXPECT_EQ(m_store->Snapshot().activeReaders, 0U);
    }
}

TEST_F(PayloadTest, MemoryPayloadMovesBytesAndKeepsSchema)
{
    Payload payload(std::string("abc"));
    EXPECT_TRUE(payload.IsMemory());

    EXPECT_EQ(std::get<std::string>(std::move(payload).TakeBytes(3)), "abc");
    // 有意核对成功消费后对象仍可观察的空载荷状态。
    // NOLINTNEXTLINE(bugprone-use-after-move)
    EXPECT_EQ(payload.ByteSize(), 0U);
}

TEST_F(PayloadTest, HotLargeAndColdSmallInputsFollowUseRatherThanSize)
{
    auto budget = std::make_shared<memory::MemoryBudget>(2 * kChunkBytes);
    const std::array<std::size_t, 2> lengths{3, kChunkBytes};
    for (const auto length : lengths) {
        const auto residence = length == 3 ? PayloadResidence::kCold : PayloadResidence::kHot;
        auto begun = PayloadReceiver::Begin(length, kChunkBytes, *m_store, budget, residence);
        ASSERT_TRUE(std::holds_alternative<PayloadReceiver>(begun));
        auto receiver = std::get<PayloadReceiver>(std::move(begun));
        ASSERT_FALSE(receiver.Write(std::string(length, 'x')));
        auto finished = receiver.Finish();
        ASSERT_TRUE(std::holds_alternative<Payload>(finished));
        auto& body = std::get<Payload>(finished);
        EXPECT_EQ(body.IsMemory(), residence == PayloadResidence::kHot);
        ASSERT_FALSE(body.MakeHot(budget));
        EXPECT_TRUE(body.IsMemory());
        EXPECT_EQ(body.MemoryBytes(), std::string(length, 'x'));
        EXPECT_EQ(m_store->UsedSize(), 0U);
        EXPECT_GE(budget->Snapshot().usedBytes, length + 1);
        ASSERT_FALSE(body.Spill(*m_store));
        EXPECT_FALSE(body.IsMemory());
        EXPECT_EQ(budget->Snapshot().usedBytes, 0U);
        EXPECT_EQ(m_store->UsedSize(), length);
        ASSERT_FALSE(body.MakeHot(budget));
        body.Release();
        EXPECT_EQ(body.ByteSize(), 0U);
        EXPECT_EQ(budget->Snapshot().usedBytes, 0U);
        EXPECT_EQ(m_store->UsedSize(), 0U);
    }
}

TEST_F(PayloadTest, FailedCoolingRetainsOriginalBodyAndBudget)
{
    auto budget = std::make_shared<memory::MemoryBudget>(kChunkBytes);
    Payload input(std::string("original"));
    ASSERT_FALSE(input.MakeHot(budget));
    const auto used = budget->Snapshot().usedBytes;
    ASSERT_FALSE(m_store->Reserve("occupied", 2 * kChunkBytes));
    ASSERT_FALSE(m_store->Reserve("occupied2", 2 * kChunkBytes));
    EXPECT_TRUE(input.Spill(*m_store));
    EXPECT_TRUE(input.IsMemory());
    EXPECT_EQ(input.MemoryBytes(), "original");
    EXPECT_EQ(budget->Snapshot().usedBytes, used);
    EXPECT_TRUE(m_store->Release("occupied"));
    EXPECT_TRUE(m_store->Release("occupied2"));
}

TEST_F(PayloadTest, SmallHotInputFallsBackToFileWhenStringCapacityExceedsMemoryBudget)
{
    auto budget = std::make_shared<memory::MemoryBudget>(8);
    auto begun = PayloadReceiver::Begin(1, 1, *m_store, budget, PayloadResidence::kHot);
    ASSERT_TRUE(std::holds_alternative<PayloadReceiver>(begun));
    auto receiver = std::get<PayloadReceiver>(std::move(begun));
    ASSERT_FALSE(receiver.Write("x"));
    auto finished = receiver.Finish();
    ASSERT_TRUE(std::holds_alternative<Payload>(finished));
    auto& body = std::get<Payload>(finished);
    EXPECT_FALSE(body.IsMemory());
    EXPECT_EQ(body.ByteSize(), 1U);
    EXPECT_EQ(budget->Snapshot().usedBytes, 0U);
    EXPECT_EQ(m_store->UsedSize(), 1U);
    EXPECT_EQ(std::get<std::string>(std::move(body).TakeBytes(1)), "x");
    EXPECT_EQ(m_store->UsedSize(), 0U);

    auto empty = PayloadReceiver::Begin(0, 0, *m_store, budget, PayloadResidence::kHot);
    ASSERT_TRUE(std::holds_alternative<PayloadReceiver>(empty));
    auto emptyResult = std::get<PayloadReceiver>(empty).Finish();
    ASSERT_TRUE(std::holds_alternative<Payload>(emptyResult));
    EXPECT_TRUE(std::get<Payload>(emptyResult).IsMemory());
    EXPECT_EQ(budget->Snapshot().usedBytes, 0U);
    EXPECT_EQ(m_store->UsedSize(), 0U);
}

TEST_F(PayloadTest, ReleaseAndMoveAssignmentDestroyReplacedHeapCapacityBeforeReturningItsLease)
{
    auto budget = std::make_shared<memory::MemoryBudget>(4096);
    Payload previous(std::string(512, 'x'));
    Payload replacement(std::string("a"));
    ASSERT_FALSE(previous.MakeHot(budget));
    ASSERT_FALSE(replacement.MakeHot(budget));
    const auto replacementCapacity = replacement.MemoryBytes().capacity();

    previous = std::move(replacement);

    EXPECT_EQ(previous.MemoryBytes(), "a");
    EXPECT_EQ(previous.MemoryBytes().capacity(), replacementCapacity);
    EXPECT_EQ(budget->Snapshot().usedBytes, replacementCapacity + 1);
    Payload heap(std::string(512, 'y'));
    ASSERT_FALSE(heap.MakeHot(budget));
    heap.Release();
    EXPECT_EQ(heap.MemoryBytes().capacity(), std::string{}.capacity());
    previous.Release();
    EXPECT_EQ(budget->Snapshot().usedBytes, 0U);
}

TEST_F(PayloadTest, ReceiverMoveAssignmentReplacesLargeBufferWithTheIncomingCapacityAndLease)
{
    auto budget = std::make_shared<memory::MemoryBudget>(4096);
    auto discarded = PayloadReceiver::Begin(512, 512, *m_store, budget);
    auto incoming = PayloadReceiver::Begin(1, 1, *m_store, budget);
    ASSERT_TRUE(std::holds_alternative<PayloadReceiver>(discarded));
    ASSERT_TRUE(std::holds_alternative<PayloadReceiver>(incoming));
    auto receiver = std::get<PayloadReceiver>(std::move(discarded));
    auto replacement = std::get<PayloadReceiver>(std::move(incoming));
    ASSERT_FALSE(replacement.Write("a"));

    receiver = std::move(replacement);
    auto finished = receiver.Finish();

    ASSERT_TRUE(std::holds_alternative<Payload>(finished));
    auto& body = std::get<Payload>(finished);
    EXPECT_EQ(body.MemoryBytes(), "a");
    EXPECT_EQ(body.MemoryBytes().capacity(), std::string{}.capacity());
    EXPECT_EQ(budget->Snapshot().usedBytes, body.MemoryBytes().capacity() + 1);
    body.Release();
    EXPECT_EQ(budget->Snapshot().usedBytes, 0U);
}

TEST_F(PayloadTest, FailedWarmingPreservesTheCompleteOriginalBodyWithoutLeakingReservation)
{
    auto budget = std::make_shared<memory::MemoryBudget>(8);
    Payload memory(std::string("abc"));
    EXPECT_TRUE(memory.MakeHot(budget));
    EXPECT_EQ(memory.MemoryBytes(), "abc");
    EXPECT_EQ(budget->Snapshot().usedBytes, 0U);

    auto begun = PayloadReceiver::Begin(3, 3, *m_store, {}, PayloadResidence::kCold);
    auto receiver = std::get<PayloadReceiver>(std::move(begun));
    ASSERT_FALSE(receiver.Write("abc"));
    auto finished = receiver.Finish();
    ASSERT_TRUE(std::holds_alternative<Payload>(finished));
    auto& file = std::get<Payload>(finished);
    EXPECT_TRUE(file.MakeHot(budget));
    EXPECT_FALSE(file.IsMemory());
    EXPECT_EQ(budget->Snapshot().usedBytes, 0U);
    EXPECT_EQ(m_store->UsedSize(), 3U);
    EXPECT_EQ(std::get<std::string>(std::move(file).TakeBytes(3)), "abc");
    EXPECT_EQ(m_store->UsedSize(), 0U);
}

TEST_F(PayloadTest, FailedFileCreationDuringCoolingRollsBackAndRetainsTheOriginalMemory)
{
    storage::FileStoreOptions options;
    options.directory = m_directory / "removed-store";
    options.minFreeSize = 0;
    storage::FileStore removed(options);
    std::filesystem::remove_all(options.directory);
    auto budget = std::make_shared<memory::MemoryBudget>(1024);
    Payload input(std::string("original"));
    ASSERT_FALSE(input.MakeHot(budget));
    const auto used = budget->Snapshot().usedBytes;

    EXPECT_TRUE(input.Spill(removed));

    EXPECT_EQ(input.MemoryBytes(), "original");
    EXPECT_EQ(budget->Snapshot().usedBytes, used);
    EXPECT_EQ(removed.UsedSize(), 0U);
    EXPECT_EQ(removed.EntryCount(), 0U);
}

TEST_F(PayloadTest, ReceiverRejectsBudgetAndShortInput)
{
    auto oversized = PayloadReceiver::Begin(4, 3, *m_store);
    EXPECT_EQ(std::get<storage::FileFailure>(oversized).code, storage::FileCode::kCapacity);
    auto begun = PayloadReceiver::Begin(3, 3, *m_store);
    auto receiver = std::get<PayloadReceiver>(std::move(begun));
    ASSERT_FALSE(receiver.Write("ab"));
    EXPECT_TRUE(std::holds_alternative<storage::FileFailure>(receiver.Finish()));
    auto shortInput = PayloadReceiver::Begin(kSampleBytes + 1, kChunkBytes, *m_store, {}, PayloadResidence::kCold);
    auto shortReceiver = std::get<PayloadReceiver>(std::move(shortInput));
    ASSERT_FALSE(shortReceiver.Write("partial"));
    EXPECT_TRUE(std::holds_alternative<storage::FileFailure>(shortReceiver.Finish()));
    EXPECT_EQ(m_store->UsedSize(), 0U);
}

TEST_F(PayloadTest, ReceiverMoveTransfersPartialInputAndRejectsMovedSource)
{
    const std::array<std::size_t, 2> lengths{3, kSampleBytes + 1};
    for (const auto length : lengths) {
        const auto bytes = length == 3 ? std::string("abc") : std::string(length, 'x');
        auto begun = PayloadReceiver::Begin(
            length, kChunkBytes, *m_store, {}, length <= kSampleBytes ? PayloadResidence::kHot : PayloadResidence::kCold
        );
        ASSERT_TRUE(std::holds_alternative<PayloadReceiver>(begun));
        auto source = std::get<PayloadReceiver>(std::move(begun));
        ASSERT_FALSE(source.Write(std::string_view(bytes).substr(0, 1)));

        PayloadReceiver receiver(std::move(source));
        // 移后接收器的公开合同要求 Write/Finish 返回 kNotReady，故意验证此合法状态。
        // NOLINTNEXTLINE(bugprone-use-after-move,clang-analyzer-cplusplus.Move)
        const auto rejected = source.Write("more");
        if (!rejected.has_value()) {
            FAIL() << "移后接收器必须拒绝继续写入";
        }
        EXPECT_EQ(rejected->code, storage::FileCode::kNotReady);
        EXPECT_EQ(std::get<storage::FileFailure>(source.Finish()).code, storage::FileCode::kNotReady);
        ASSERT_FALSE(receiver.Write(std::string_view(bytes).substr(1)));
        auto finished = receiver.Finish();
        ASSERT_TRUE(std::holds_alternative<Payload>(finished));
        EXPECT_EQ(std::get<std::string>(std::move(std::get<Payload>(finished)).TakeBytes(kChunkBytes)), bytes);
        EXPECT_EQ(std::get<storage::FileFailure>(receiver.Finish()).code, storage::FileCode::kNotReady);
    }
    EXPECT_EQ(m_store->UsedSize(), 0U);
}

TEST_F(PayloadTest, ReceiverMoveAssignmentRollsBackReplacedFileAndTransfersRemainingInput)
{
    const std::array<std::size_t, 2> lengths{3, kSampleBytes + 1};
    for (const auto length : lengths) {
        auto discarded = PayloadReceiver::Begin(kSampleBytes + 2, kChunkBytes, *m_store, {}, PayloadResidence::kCold);
        ASSERT_TRUE(std::holds_alternative<PayloadReceiver>(discarded));
        auto receiver = std::get<PayloadReceiver>(std::move(discarded));
        ASSERT_FALSE(receiver.Write("discarded"));

        const auto bytes = length == 3 ? std::string("abc") : std::string(length, 'x');
        auto begun = PayloadReceiver::Begin(
            length, kChunkBytes, *m_store, {}, length <= kSampleBytes ? PayloadResidence::kHot : PayloadResidence::kCold
        );
        ASSERT_TRUE(std::holds_alternative<PayloadReceiver>(begun));
        auto source = std::get<PayloadReceiver>(std::move(begun));
        ASSERT_FALSE(source.Write(std::string_view(bytes).substr(0, 1)));
        receiver = std::move(source);

        const auto remainingFileSize = length > kSampleBytes ? length : 0;
        EXPECT_EQ(m_store->UsedSize(), remainingFileSize);
        EXPECT_EQ(m_store->EntryCount(), length > kSampleBytes ? 1U : 0U);
        // 移后接收器的公开合同要求 Write/Finish 返回 kNotReady，故意验证此合法状态。
        // NOLINTNEXTLINE(bugprone-use-after-move,clang-analyzer-cplusplus.Move)
        const auto rejected = source.Write("more");
        if (!rejected.has_value()) {
            FAIL() << "移后接收器必须拒绝继续写入";
        }
        EXPECT_EQ(rejected->code, storage::FileCode::kNotReady);
        EXPECT_EQ(std::get<storage::FileFailure>(source.Finish()).code, storage::FileCode::kNotReady);
        ASSERT_FALSE(receiver.Write(std::string_view(bytes).substr(1)));
        auto finished = receiver.Finish();
        ASSERT_TRUE(std::holds_alternative<Payload>(finished));
        EXPECT_EQ(std::get<std::string>(std::move(std::get<Payload>(finished)).TakeBytes(kChunkBytes)), bytes);
    }
    EXPECT_EQ(m_store->UsedSize(), 0U);
    EXPECT_EQ(m_store->EntryCount(), 0U);
}

TEST_F(PayloadTest, CachedInputsCountActualFileLeasesUntilReleased)
{
    std::vector<Payload> inputs;
    for (int index = 0; index < 5; ++index) {
        auto begun = PayloadReceiver::Begin(kSampleBytes + 1, kChunkBytes, *m_store, {}, PayloadResidence::kCold);
        auto receiver = std::get<PayloadReceiver>(std::move(begun));
        ASSERT_FALSE(receiver.Write(std::string(kSampleBytes + 1, 'x')));
        auto result = receiver.Finish();
        ASSERT_TRUE(std::holds_alternative<Payload>(result));
        inputs.push_back(std::get<Payload>(std::move(result)));
    }
    EXPECT_EQ(m_store->Snapshot().activeReaders, inputs.size());
    EXPECT_EQ(m_store->UsedSize(), 5 * (kSampleBytes + 1));
    inputs.clear();
    EXPECT_EQ(m_store->Snapshot().activeReaders, 0U);
    EXPECT_EQ(m_store->UsedSize(), 0U);
}

TEST_F(PayloadTest, SsoGrowthIsReservedBeforeChoosingHotReception)
{
    const auto smallCapacity = std::string{}.capacity();
    const auto length = smallCapacity + 1;
    auto budget = std::make_shared<memory::MemoryBudget>(length + 1);
    auto begun = PayloadReceiver::Begin(length, kChunkBytes, *m_store, budget);
    ASSERT_TRUE(std::holds_alternative<PayloadReceiver>(begun));
    auto receiver = std::get<PayloadReceiver>(std::move(begun));
    ASSERT_FALSE(receiver.Write(std::string(length, 's')));
    auto finished = receiver.Finish();
    ASSERT_TRUE(std::holds_alternative<Payload>(finished));
    EXPECT_FALSE(std::get<Payload>(finished).IsMemory());
    EXPECT_EQ(budget->Snapshot().peakBytes, 0U);
}

TEST_F(PayloadTest, ExistingHotLeaseMustBelongToTheCurrentProcessBudget)
{
    auto source = std::make_shared<memory::MemoryBudget>(128);
    auto destination = std::make_shared<memory::MemoryBudget>(128);
    auto lease = source->TryAcquire(16);
    if (!lease.has_value()) {
        FAIL() << "来源预算必须能够预留测试正文";
    }
    Payload input("abc", std::move(lease.value()));
    const auto failure = input.MakeHot(destination);
    if (!failure.has_value()) {
        FAIL() << "跨进程预算的已有租约必须被拒绝";
    }
    EXPECT_EQ(failure.value().code, storage::FileCode::kInvalidArgument);
    EXPECT_EQ(input.MemoryBytes(), "abc");
    EXPECT_EQ(source->Snapshot().usedBytes, 16U);
    EXPECT_EQ(destination->Snapshot().usedBytes, 0U);
}

TEST_F(PayloadTest, ReceiverRetainsCompleteFileAfterStoreDestruction)
{
    auto begun = PayloadReceiver::Begin(kSampleBytes + 1, kChunkBytes, *m_store, {}, PayloadResidence::kCold);
    auto receiver = std::get<PayloadReceiver>(std::move(begun));
    m_store.reset();
    ASSERT_FALSE(receiver.Write(std::string(kSampleBytes + 1, 'x')));
    auto result = receiver.Finish();
    ASSERT_TRUE(std::holds_alternative<Payload>(result));
    auto& payload = std::get<Payload>(result);
    EXPECT_EQ(std::get<std::string>(std::move(payload).TakeBytes(kChunkBytes)), std::string(kSampleBytes + 1, 'x'));
}
TEST_F(PayloadTest, HotMemoryRequiresLeaseToCoverActualCapacity)
{
    auto budget = std::make_shared<memory::MemoryBudget>(2048);
    auto lease = budget->TryAcquire(1);
    ASSERT_TRUE(lease);
    Payload result(std::string(1024, 'r'), std::move(*lease));
    auto failure = result.MakeHot(budget);
    ASSERT_TRUE(failure);
    EXPECT_EQ(failure->code, storage::FileCode::kInvalidArgument);
    EXPECT_EQ(budget->Snapshot().usedBytes, 1U);
    result.Release();
    EXPECT_EQ(budget->Snapshot().usedBytes, 0U);
}
TEST_F(PayloadTest, MemoryReceiverTransfersOriginalBufferAndBudgetWithoutFile)
{
    auto budget = std::make_shared<memory::MemoryBudget>(2 * kSampleBytes);
    auto begun = PayloadReceiver::BeginMemory(kSampleBytes, kSampleBytes, budget);
    ASSERT_TRUE(std::holds_alternative<PayloadReceiver>(begun));
    auto receiver = std::get<PayloadReceiver>(std::move(begun));
    EXPECT_GT(budget->Snapshot().usedBytes, 0U);
    const std::string bytes(kSampleBytes, 'r');
    ASSERT_FALSE(receiver.Write(bytes));
    const auto used = budget->Snapshot().usedBytes;
    auto finished = receiver.Finish();
    ASSERT_TRUE(std::holds_alternative<Payload>(finished));
    auto result = std::get<Payload>(std::move(finished));
    EXPECT_TRUE(result.IsMemory());
    EXPECT_EQ(result.MemoryBytes(), bytes);
    EXPECT_EQ(budget->Snapshot().usedBytes, used);
    EXPECT_EQ(m_store->EntryCount(), 0U);
    auto moved = std::move(result);
    EXPECT_EQ(budget->Snapshot().usedBytes, used);
    moved.Release();
    EXPECT_EQ(budget->Snapshot().usedBytes, 0U);
}
TEST_F(PayloadTest, MemoryReceiverRejectsInsufficientBudgetAndNeverSpills)
{
    auto budget = std::make_shared<memory::MemoryBudget>(kSampleBytes);
    auto begun = PayloadReceiver::BeginMemory(kSampleBytes, kSampleBytes, budget);
    ASSERT_TRUE(std::holds_alternative<storage::FileFailure>(begun));
    EXPECT_EQ(std::get<storage::FileFailure>(begun).code, storage::FileCode::kCapacity);
    EXPECT_EQ(budget->Snapshot().usedBytes, 0U);
    EXPECT_EQ(m_store->EntryCount(), 0U);
    EXPECT_TRUE(std::holds_alternative<storage::FileFailure>(PayloadReceiver::BeginMemory(2, 1, budget)));
    EXPECT_TRUE(std::holds_alternative<storage::FileFailure>(PayloadReceiver::BeginMemory(0, 1, {})));
}
TEST_F(PayloadTest, IncompleteMemoryReceiverReleasesBudgetAndDoesNotDeliverPartialBody)
{
    auto budget = std::make_shared<memory::MemoryBudget>(1024);
    auto begun = PayloadReceiver::BeginMemory(100, 100, budget);
    ASSERT_TRUE(std::holds_alternative<PayloadReceiver>(begun));
    auto receiver = std::get<PayloadReceiver>(std::move(begun));
    ASSERT_FALSE(receiver.Write("partial"));
    EXPECT_GT(budget->Snapshot().usedBytes, 0U);
    EXPECT_TRUE(std::holds_alternative<storage::FileFailure>(receiver.Finish()));
    EXPECT_EQ(budget->Snapshot().usedBytes, 0U);
}
TEST_F(PayloadTest, ZeroLengthMemoryResultTransfersAndReleasesItsActualCapacity)
{
    auto budget = std::make_shared<memory::MemoryBudget>(32);
    auto begun = PayloadReceiver::BeginMemory(0, 0, budget);
    ASSERT_TRUE(std::holds_alternative<PayloadReceiver>(begun));
    auto finished = std::get<PayloadReceiver>(begun).Finish();
    ASSERT_TRUE(std::holds_alternative<Payload>(finished));
    auto result = std::get<Payload>(std::move(finished));
    EXPECT_TRUE(result.MemoryBytes().empty());
    EXPECT_GT(budget->Snapshot().usedBytes, 0U);
    result.Release();
    EXPECT_EQ(budget->Snapshot().usedBytes, 0U);
}
}  // namespace
}  // namespace dcp::payload
