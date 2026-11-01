#include <algorithm>
#include <array>
#include <csignal>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include <gtest/gtest.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "infra/identity/Uuid.h"
#include "infra/storage/FileStore.h"

namespace dcp {
namespace {
class FileStoreTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_directory = std::filesystem::temp_directory_path() / ("dcp-result-" + GenerateUuidV4());
        m_options.directory = m_directory;
        m_options.maxTotalSize = 1024;
        m_options.maxFileSize = 1024;
        m_options.minFreeSize = 0;
        m_store = std::make_unique<storage::FileStore>(m_options);
    }
    void TearDown() override
    {
        chmod(m_directory.c_str(), 0700);
        m_store.reset();
        std::filesystem::remove_all(m_directory);
    }
    storage::FileWriter Begin(const std::string& objectId, std::size_t length, std::size_t budget = 1024)
    {
        if (const auto failure = m_store->Reserve(objectId, budget)) {
            throw std::runtime_error(failure->message);
        }
        auto begun = m_store->BeginWrite(objectId, length);
        if (const auto* failure = std::get_if<storage::FileFailure>(&begun)) {
            throw std::runtime_error(failure->message);
        }
        return std::get<storage::FileWriter>(std::move(begun));
    }
    storage::FileLease Publish(const std::string& objectId, const std::string& bytes, std::size_t budget = 1024)
    {
        auto writer = Begin(objectId, bytes.size(), budget);
        if (const auto failure = writer.Write(bytes)) {
            throw std::runtime_error(failure->message);
        }
        auto committed = writer.Commit();
        if (const auto* failure = std::get_if<storage::FileFailure>(&committed)) {
            throw std::runtime_error(failure->message);
        }
        auto transferred = writer.TakeFile();
        if (const auto* failure = std::get_if<storage::FileFailure>(&transferred)) {
            throw std::runtime_error(failure->message);
        }
        return std::get<storage::FileLease>(std::move(transferred));
    }
    std::string Read(storage::FileLease& lease)
    {
        std::string bytes(lease.Size(), '\0');
        std::size_t count = 0;
        std::string error;
        EXPECT_TRUE(lease.Read(0, bytes.data(), bytes.size(), count, error)) << error;
        EXPECT_EQ(count, bytes.size());
        return bytes;
    }
    std::filesystem::path PublishedPath() const
    {
        for (const auto& entry : std::filesystem::directory_iterator(m_directory)) {
            if (entry.path().extension() == ".bin") {
                return entry.path();
            }
        }
        return {};
    }
    std::filesystem::path m_directory;
    storage::FileStoreOptions m_options;
    std::unique_ptr<storage::FileStore> m_store;
};

TEST_F(FileStoreTest, BinaryBytesAndOffsetsRemainExactAfterAtomicPublication)
{
    const std::string data(
        "\0\xff\xfe\x7f"
        "abc\0",
        8
    );
    auto lease = Publish("job-a", data);
    EXPECT_EQ(m_store->UsedSize(), data.size());
    EXPECT_EQ(m_store->Snapshot().reservedSize, 0U);
    EXPECT_EQ(Read(lease), data);
    std::array<char, 3> buffer{};
    std::size_t count = 0;
    std::string error;
    ASSERT_TRUE(lease.Read(1, buffer.data(), buffer.size(), count, error));
    EXPECT_EQ(std::string(buffer.data(), count), data.substr(1, 3));
}

TEST_F(FileStoreTest, WrittenBytesStopCountingAsUnwrittenBeforeCommitAndRollback)
{
    {
        auto writer = Begin("streaming", 6, 10);
        EXPECT_EQ(m_store->Snapshot().reservedSize, 10U);
        ASSERT_FALSE(writer.Write("ab"));
        EXPECT_EQ(m_store->Snapshot().reservedSize, 8U);
        EXPECT_EQ(m_store->UsedSize(), 10U);
        ASSERT_FALSE(writer.Write("cdef"));
        EXPECT_EQ(m_store->Snapshot().reservedSize, 4U);
        ASSERT_TRUE(std::holds_alternative<storage::FilePublication>(writer.Commit()));
        EXPECT_EQ(m_store->Snapshot().reservedSize, 0U);
        EXPECT_EQ(m_store->UsedSize(), 6U);
    }
    EXPECT_EQ(m_store->UsedSize(), 0U);
    {
        auto writer = Begin("abandoned", 6, 10);
        ASSERT_FALSE(writer.Write("ab"));
        EXPECT_EQ(m_store->Snapshot().reservedSize, 8U);
    }
    EXPECT_EQ(m_store->UsedSize(), 0U);
    EXPECT_EQ(m_store->Snapshot().reservedSize, 0U);
}

TEST_F(FileStoreTest, PartialWriteFailureKeepsOnlyTheUnwrittenRemainderUntilWriterRollback)
{
    EXPECT_EXIT(
        {
            rlimit limit{};
            if (getrlimit(RLIMIT_FSIZE, &limit) != 0 || limit.rlim_max < 3) {
                ::_exit(1);
            }
            limit.rlim_cur = 3;
            if (setrlimit(RLIMIT_FSIZE, &limit) != 0 || std::signal(SIGXFSZ, SIG_IGN) == SIG_ERR) {
                ::_exit(2);
            }
            {
                auto writer = Begin("partial-write", 8, 8);
                const auto failed = writer.Write("abcdefgh");
                if (!failed || failed->code != storage::FileCode::kStorageError) {
                    ::_exit(3);
                }
                const auto snapshot = m_store->Snapshot();
                if (snapshot.reservedSize != 5 || snapshot.usedSize != 8 || snapshot.entries != 0) {
                    ::_exit(4);
                }
            }
            const auto released = m_store->Snapshot();
            if (released.reservedSize != 0 || released.usedSize != 0) {
                ::_exit(5);
            }
            ::_exit(0);
        },
        ::testing::ExitedWithCode(0), ""
    );
}

TEST_F(FileStoreTest, ReservationsRejectCapacityBeforeExecutionAndNeverEvictExistingFile)
{
    ASSERT_FALSE(m_store->Reserve("pending", 800));
    EXPECT_EQ(m_store->Snapshot().reservedSize, 800U);
    const auto failure = m_store->Reserve("second", 400);
    if (!failure) {
        FAIL() << "容量不足的存储预留应返回失败原因";
    }
    EXPECT_EQ(failure->code, storage::FileCode::kCapacity);
    EXPECT_TRUE(m_store->Release("pending"));
    auto lease = Publish("saved", std::string(800, 'x'), 800);
    EXPECT_TRUE(m_store->Reserve("second", 400));
    EXPECT_EQ(m_store->EntryCount(), 0U);
    EXPECT_EQ(m_store->Snapshot().activeReaders, 1U);
    EXPECT_EQ(Read(lease), std::string(800, 'x'));
}

TEST_F(FileStoreTest, TransferredFileKeepsBytesUntilLastLeaseEnds)
{
    const std::string data(700, 'a');
    std::filesystem::path path;
    {
        auto lease = Publish("job-a", data, 700);
        path = PublishedPath();
        EXPECT_EQ(m_store->EntryCount(), 0U);
        EXPECT_FALSE(m_store->Release("job-a"));
        EXPECT_EQ(m_store->UsedSize(), data.size());
        EXPECT_TRUE(std::filesystem::exists(path));
        EXPECT_EQ(Read(lease), data);
        EXPECT_TRUE(m_store->Reserve("job-b", 400));
    }
    EXPECT_EQ(m_store->UsedSize(), 0U);
    EXPECT_EQ(m_store->Snapshot().activeReaders, 0U);
    EXPECT_FALSE(std::filesystem::exists(path));
    EXPECT_FALSE(m_store->Reserve("job-b", 400));
}

TEST_F(FileStoreTest, TransferOnlyOnceAndMoveAssignmentReleasesReplacedLease)
{
    auto writer = Begin("first", 5);
    ASSERT_FALSE(writer.Write("first"));
    ASSERT_TRUE(std::holds_alternative<storage::FilePublication>(writer.Commit()));
    EXPECT_EQ(m_store->Snapshot().activeReaders, 0U);
    auto first = writer.TakeFile();
    ASSERT_TRUE(std::holds_alternative<storage::FileLease>(first));
    EXPECT_EQ(std::get<storage::FileFailure>(writer.TakeFile()).code, storage::FileCode::kNotReady);
    auto second = Publish("second", "next", 4);
    EXPECT_EQ(m_store->Snapshot().activeReaders, 2U);
    std::get<storage::FileLease>(first) = std::move(second);
    EXPECT_EQ(m_store->Snapshot().activeReaders, 1U);
    EXPECT_EQ(m_store->UsedSize(), 4U);
    EXPECT_EQ(Read(std::get<storage::FileLease>(first)), "next");
}

TEST_F(FileStoreTest, OversizedOrFailedWriteReleasesReservationWithoutSuccessfulFile)
{
    ASSERT_FALSE(m_store->Reserve("large", 3));
    EXPECT_TRUE(std::holds_alternative<storage::FileFailure>(m_store->BeginWrite("large", 4)));
    EXPECT_EQ(m_store->UsedSize(), 0U);
    EXPECT_EQ(m_store->EntryCount(), 0U);
    ASSERT_FALSE(m_store->Reserve("denied", 20));
    ASSERT_EQ(chmod(m_directory.c_str(), 0500), 0);
    const auto begun = m_store->BeginWrite("denied", 5);
    EXPECT_EQ(chmod(m_directory.c_str(), 0700), 0);
    EXPECT_TRUE(std::holds_alternative<storage::FileFailure>(begun));
    EXPECT_EQ(m_store->UsedSize(), 0U);
    EXPECT_EQ(m_store->EntryCount(), 0U);
}

TEST_F(FileStoreTest, IdentifiersNeverBecomePathsAndReleaseOnlyOwnedFiles)
{
    std::ofstream(m_directory / "user-data") << "keep";
    {
        auto lease = Publish("../../user-data", "bytes");
        EXPECT_EQ(Read(lease), "bytes");
    }
    std::ifstream input(m_directory / "user-data");
    std::string value;
    input >> value;
    EXPECT_EQ(value, "keep");
}

TEST_F(FileStoreTest, EmptySuccessfulFileAndNotReadyAreDistinct)
{
    auto writer = Begin("empty", 0, 1);
    EXPECT_EQ(std::get<storage::FileFailure>(writer.TakeFile()).code, storage::FileCode::kNotReady);
    ASSERT_TRUE(std::holds_alternative<storage::FilePublication>(writer.Commit()));
    auto transferred = writer.TakeFile();
    ASSERT_TRUE(std::holds_alternative<storage::FileLease>(transferred));
    EXPECT_EQ(Read(std::get<storage::FileLease>(transferred)), "");
    EXPECT_EQ(m_store->UsedSize(), 0U);
    EXPECT_EQ(m_store->Snapshot().activeReaders, 1U);
}

TEST_F(FileStoreTest, EmptyCommittedTransactionCountsAgainstEntryLimitUntilTransferred)
{
    m_store.reset();
    m_options.maxEntries = 1;
    m_store = std::make_unique<storage::FileStore>(m_options);
    auto writer = Begin("empty", 0, 1);
    ASSERT_TRUE(std::holds_alternative<storage::FilePublication>(writer.Commit()));
    EXPECT_EQ(m_store->UsedSize(), 0U);
    const auto rejected = m_store->Reserve("next", 1);
    if (!rejected) {
        FAIL() << "存储预留应被拒绝并返回失败原因";
    }
    EXPECT_EQ(rejected->code, storage::FileCode::kCapacity);
    auto transferred = writer.TakeFile();
    ASSERT_TRUE(std::holds_alternative<storage::FileLease>(transferred));
    EXPECT_FALSE(m_store->Reserve("next", 1));
}

TEST_F(FileStoreTest, AbandonedCommittedTransactionReleasesFileAndReservation)
{
    std::filesystem::path path;
    {
        auto writer = Begin("abandoned", 3);
        ASSERT_FALSE(writer.Write("abc"));
        ASSERT_TRUE(std::holds_alternative<storage::FilePublication>(writer.Commit()));
        path = PublishedPath();
        ASSERT_TRUE(std::filesystem::exists(path));
        EXPECT_EQ(m_store->EntryCount(), 1U);
    }
    EXPECT_EQ(m_store->EntryCount(), 0U);
    EXPECT_EQ(m_store->UsedSize(), 0U);
    EXPECT_FALSE(std::filesystem::exists(path));
}

TEST_F(FileStoreTest, LateTokenAndOldWriterCannotModifyReplacement)
{
    std::optional<storage::FileLease> lease;
    {
        auto oldWriter = Begin("same", 3, 3);
        const auto oldToken = m_store->ReservationToken("same");
        if (!oldToken) {
            FAIL() << "原存储预留未生成有效令牌";
        }
        ASSERT_FALSE(oldWriter.Write("old"));
        ASSERT_TRUE(m_store->Release("same", *oldToken));
        ASSERT_FALSE(m_store->Reserve("same", 3));
        const auto newToken = m_store->ReservationToken("same");
        if (!newToken) {
            FAIL() << "替换后的存储预留未生成有效令牌";
        }
        EXPECT_NE(*oldToken, *newToken);
        EXPECT_FALSE(m_store->Release("same", *oldToken));
        EXPECT_EQ(
            std::get<storage::FileFailure>(m_store->BeginWrite("same", 3, *oldToken)).code, storage::FileCode::kNotReady
        );
        auto replacement = std::get<storage::FileWriter>(m_store->BeginWrite("same", 3, *newToken));
        ASSERT_FALSE(replacement.Write("new"));
        ASSERT_TRUE(std::holds_alternative<storage::FilePublication>(replacement.Commit()));
        EXPECT_EQ(std::get<storage::FileFailure>(oldWriter.Commit()).code, storage::FileCode::kNotReady);
        lease.emplace(std::get<storage::FileLease>(replacement.TakeFile()));
    }
    EXPECT_EQ(Read(*lease), "new");
    EXPECT_EQ(m_store->UsedSize(), 3U);
}

TEST_F(FileStoreTest, RevokedCommittedWriterCannotTransferFile)
{
    auto writer = Begin("revoked", 3, 3);
    ASSERT_FALSE(writer.Write("abc"));
    ASSERT_TRUE(std::holds_alternative<storage::FilePublication>(writer.Commit()));
    ASSERT_TRUE(m_store->Release("revoked"));
    EXPECT_EQ(std::get<storage::FileFailure>(writer.TakeFile()).code, storage::FileCode::kNotFound);
    EXPECT_EQ(m_store->Snapshot().activeReaders, 0U);
    EXPECT_EQ(m_store->UsedSize(), 3U);
}

TEST_F(FileStoreTest, DirectoryOwnerLivesUntilLastLeaseEvenAfterStoreDestruction)
{
    {
        auto lease = Publish("job-a", "bytes");
        m_store.reset();
        EXPECT_THROW(storage::FileStore{m_options}, std::runtime_error);
        EXPECT_EQ(Read(lease), "bytes");
    }
    EXPECT_NO_THROW(m_store = std::make_unique<storage::FileStore>(m_options));
}

TEST_F(FileStoreTest, RestartCleansOnlyRecognizedOwnedOrphansAndRejectsConcurrentOwner)
{
    EXPECT_THROW(storage::FileStore{m_options}, std::runtime_error);
    m_store.reset();
    const auto orphan = m_directory / ("Result-" + GenerateUuidV4() + ".bin");
    const auto temporary = m_directory / ("Result-" + GenerateUuidV4() + ".tmp");
    const auto unrelated = m_directory / "Result-user.bin";
    std::ofstream(orphan) << "old";
    std::ofstream(temporary) << "partial";
    std::ofstream(unrelated) << "keep";
    m_store = std::make_unique<storage::FileStore>(m_options);
    EXPECT_FALSE(std::filesystem::exists(orphan));
    EXPECT_FALSE(std::filesystem::exists(temporary));
    EXPECT_TRUE(std::filesystem::exists(unrelated));
    EXPECT_EQ(m_store->EntryCount(), 0U);
}

TEST_F(FileStoreTest, RestartReclaimsInterruptedWriteAndUntransferredCommit)
{
    m_store.reset();
    std::ofstream(m_directory / "keep.txt") << "普通文件";
    for (const bool commitBeforeExit : {false, true}) {
        SCOPED_TRACE(commitBeforeExit);
        const auto child = fork();
        ASSERT_GE(child, 0);
        if (child == 0) {
            try {
                storage::FileStore store(m_options);
                if (store.Reserve("crashed", 3)) {
                    _exit(1);
                }
                auto begun = store.BeginWrite("crashed", 3);
                auto* writer = std::get_if<storage::FileWriter>(&begun);
                if (!writer || writer->Write("abc") ||
                    (commitBeforeExit && !std::holds_alternative<storage::FilePublication>(writer->Commit()))) {
                    _exit(2);
                }
                raise(SIGSTOP);
                _exit(3);
            } catch (...) {
                _exit(4);
            }
        }
        int status = 0;
        ASSERT_EQ(waitpid(child, &status, WUNTRACED), child);
        ASSERT_TRUE(WIFSTOPPED(status));
        ASSERT_EQ(kill(child, SIGKILL), 0);
        ASSERT_EQ(waitpid(child, &status, 0), child);
        ASSERT_TRUE(WIFSIGNALED(status));
        EXPECT_EQ(WTERMSIG(status), SIGKILL);
        std::size_t candidates = 0;
        for (const auto& entry : std::filesystem::directory_iterator(m_directory)) {
            if (entry.path().extension() == ".tmp" || entry.path().extension() == ".bin") {
                ++candidates;
            }
        }
        EXPECT_EQ(candidates, 1U);
        m_store = std::make_unique<storage::FileStore>(m_options);
        EXPECT_EQ(m_store->EntryCount(), 0U);
        EXPECT_EQ(m_store->UsedSize(), 0U);
        for (const auto& entry : std::filesystem::directory_iterator(m_directory)) {
            EXPECT_NE(entry.path().extension(), ".tmp");
            EXPECT_NE(entry.path().extension(), ".bin");
        }
        EXPECT_TRUE(std::filesystem::exists(m_directory / "keep.txt"));
        m_store.reset();
    }
}

TEST_F(FileStoreTest, HistoricalIndexRefusesStartupBeforeCleaningAnyFiles)
{
    m_store.reset();
    const auto path = m_directory / ("Result-" + GenerateUuidV4() + ".bin");
    std::ofstream(path) << "historical";
    std::ofstream(m_directory / "results.sqlite3") << "historical index";
    EXPECT_THROW(storage::FileStore{m_options}, std::runtime_error);
    EXPECT_EQ(std::filesystem::file_size(path), 10U);
    EXPECT_EQ(std::filesystem::file_size(m_directory / "results.sqlite3"), 16U);
}

TEST_F(FileStoreTest, GenerationCleanupPreservesHistoricalIndexAndItsFiles)
{
    const auto historical = m_directory / GenerateUuidV4();
    std::filesystem::create_directory(historical);
    std::ofstream(historical / ".DcpResultOwner");
    std::ofstream(historical / "results.sqlite3") << "historical index";
    const auto file = historical / ("Result-" + GenerateUuidV4() + ".bin");
    std::ofstream(file) << "historical";
    auto options = m_options;
    options.directory = m_directory / GenerateUuidV4();
    options.cleanupInactiveGenerations = true;
    storage::FileStore next(options);
    EXPECT_EQ(std::filesystem::file_size(file), 10U);
    EXPECT_EQ(std::filesystem::file_size(historical / "results.sqlite3"), 16U);
    EXPECT_TRUE(std::filesystem::exists(historical / ".DcpResultOwner"));
}

TEST_F(FileStoreTest, DiskSafetyWatermarkRefusesReservation)
{
    m_store.reset();
    m_options.minFreeSize = std::numeric_limits<std::size_t>::max();
    m_store = std::make_unique<storage::FileStore>(m_options);
    const auto failure = m_store->Reserve("job-a", 100);
    if (!failure) {
        FAIL() << "容量不足的存储预留应返回失败原因";
    }
    EXPECT_EQ(failure->code, storage::FileCode::kCapacity);
    EXPECT_EQ(m_store->UsedSize(), 0U);
}

TEST_F(FileStoreTest, FileDamageFailsReadingInsteadOfReturningTruncatedSuccess)
{
    auto lease = Publish("job-a", "original");
    std::filesystem::resize_file(PublishedPath(), 2);
    std::array<char, 8> buffer{};
    std::size_t count = 0;
    std::string error;
    EXPECT_FALSE(lease.Read(0, buffer.data(), buffer.size(), count, error));
    EXPECT_LT(count, buffer.size());
    EXPECT_FALSE(error.empty());
    lease.MarkReadFailed();
    EXPECT_EQ(m_store->Snapshot().readFailures, 1U);
    EXPECT_EQ(m_store->Snapshot().activeReaders, 1U);
}

TEST_F(FileStoreTest, FailedPhysicalCleanupRetainsQuotaAndStopsNewAdmissionUntilRestart)
{
    std::optional<storage::FileLease> lease(Publish("saved", "bytes"));
    const auto path = PublishedPath();
    ASSERT_EQ(chmod(m_directory.c_str(), 0500), 0);
    lease.reset();
    EXPECT_EQ(chmod(m_directory.c_str(), 0700), 0);
    EXPECT_TRUE(std::filesystem::exists(path));
    EXPECT_EQ(m_store->UsedSize(), 5U);
    EXPECT_EQ(m_store->Snapshot().activeReaders, 0U);
    EXPECT_EQ(m_store->Snapshot().cleanupFailures, 1U);
    const auto rejected = m_store->Reserve("new", 1);
    if (!rejected) {
        FAIL() << "存储预留应被拒绝并返回失败原因";
    }
    EXPECT_EQ(rejected->code, storage::FileCode::kStorageError);
    m_store.reset();
    m_store = std::make_unique<storage::FileStore>(m_options);
    EXPECT_FALSE(std::filesystem::exists(path));
    EXPECT_FALSE(m_store->Reserve("new", 1));
}

TEST_F(FileStoreTest, UnreadFileLeasesDoNotExhaustLowFileDescriptorLimit)
{
    const auto child = fork();
    ASSERT_GE(child, 0);
    if (child == 0) {
        struct rlimit limit
        {
        };
        if (getrlimit(RLIMIT_NOFILE, &limit) != 0) {
            _exit(1);
        }
        limit.rlim_cur = std::min<rlim_t>(limit.rlim_max, 128);
        if (setrlimit(RLIMIT_NOFILE, &limit) != 0) {
            _exit(2);
        }
        try {
            std::vector<storage::FileLease> leases;
            for (int index = 0; index < 512; ++index) {
                leases.push_back(Publish("saved-" + std::to_string(index), "x", 1));
            }
            char buffer = 0;
            std::size_t read = 0;
            std::string error;
            if (!leases.back().Read(0, &buffer, 1, read, error) || buffer != 'x' || read != 1 ||
                m_store->Snapshot().activeReaders != leases.size()) {
                _exit(5);
            }
            _exit(0);
        } catch (...) {
            _exit(6);
        }
    }
    int status = 0;
    ASSERT_EQ(waitpid(child, &status, 0), child);
    ASSERT_TRUE(WIFEXITED(status));
    EXPECT_EQ(WEXITSTATUS(status), 0);
}

}  // namespace
}  // namespace dcp
