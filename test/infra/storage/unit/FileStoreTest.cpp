#include <algorithm>
#include <array>
#include <chrono>
#include <csignal>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <variant>

#include <gtest/gtest.h>
#include <sqlite3.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "infra/identity/Uuid.h"
#include "infra/storage/FileStore.h"

namespace dcp {
namespace {
using namespace std::chrono_literals;

// 复用 SQLite 原生自动扩展，在作用域内借用实际 Store 连接；不向生产接口增加测试入口。
class SqliteConnectionCapture
{
public:
    SqliteConnectionCapture()
    {
        if (m_current) {
            throw std::runtime_error("测试 SQLite 连接捕获不能嵌套");
        }
        m_current = this;
        if (sqlite3_auto_extension(EntryPoint()) != SQLITE_OK) {
            m_current = nullptr;
            throw std::runtime_error("测试 SQLite 自动扩展登记失败");
        }
    }
    ~SqliteConnectionCapture()
    {
        sqlite3_cancel_auto_extension(EntryPoint());
        m_current = nullptr;
    }
    sqlite3* database = nullptr;

private:
    static int Capture(sqlite3* connection, char**, const sqlite3_api_routines*)
    {
        if (m_current) {
            m_current->database = connection;
        }
        return SQLITE_OK;
    }
    static void (*EntryPoint())() { return reinterpret_cast<void (*)()>(Capture); }
    inline static thread_local SqliteConnectionCapture* m_current = nullptr;
};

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
        m_options.maxReaders = 2;
        m_store = std::make_unique<storage::FileStore>(m_options);
    }
    void TearDown() override
    {
        if (std::filesystem::exists(m_directory)) {
            chmod(m_directory.c_str(), 0700);
        }
        m_store.reset();
        std::filesystem::remove_all(m_directory);
    }
    bool Publish(const std::string& jobId, const std::string& data, std::size_t budget = 1024)
    {
        if (m_store->Reserve(jobId, budget)) {
            return false;
        }
        return std::holds_alternative<storage::FilePublication>(m_store->Publish(jobId, data));
    }
    std::string Read(storage::FileLease& lease)
    {
        std::string output(lease.Size(), '\0');
        std::size_t count = 0;
        std::string error;
        EXPECT_TRUE(lease.Read(0, output.data(), output.size(), count, error)) << error;
        EXPECT_EQ(count, output.size());
        return output;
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
    void EnablePersistence()
    {
        m_store.reset();
        m_options.retentionMode = storage::FileRetentionMode::kPersistent;
        m_options.utcNow = [this] { return m_utcNow; };
        m_store = std::make_unique<storage::FileStore>(m_options);
    }
    storage::FileRetention Retain(const std::string& id, std::chrono::milliseconds lifetime = 1h)
    {
        const auto token = m_store->ReservationToken(id);
        if (!token) {
            throw std::runtime_error("测试对象未预留");
        }
        auto retained = m_store->Retain(id, *token, lifetime);
        if (const auto* failure = std::get_if<storage::FileFailure>(&retained)) {
            throw std::runtime_error(failure->message);
        }
        return std::get<storage::FileRetention>(retained);
    }
    std::filesystem::path m_directory;
    storage::FileStoreOptions m_options;
    std::unique_ptr<storage::FileStore> m_store;
    storage::FileTimePoint m_utcNow{std::chrono::seconds(1700000000)};
};

TEST_F(FileStoreTest, PersistentActualConnectionUsesExtraSynchronousForJournalDirectoryDurability)
{
    SqliteConnectionCapture capture;
    EnablePersistence();
    ASSERT_NE(capture.database, nullptr);
    sqlite3_stmt* rawStatement = nullptr;
    ASSERT_EQ(sqlite3_prepare_v2(capture.database, "PRAGMA synchronous", -1, &rawStatement, nullptr), SQLITE_OK);
    const std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> statement(rawStatement, sqlite3_finalize);
    ASSERT_EQ(sqlite3_step(statement.get()), SQLITE_ROW);
    EXPECT_EQ(sqlite3_column_int(statement.get(), 0), 3);
    ASSERT_TRUE(Publish("kept", "result"));
    Retain("kept");
    EXPECT_TRUE(m_store->Release("kept"));
    EXPECT_EQ(m_store->UsedSize(), 0U);
}

TEST_F(FileStoreTest, PersistentRestartRestoresBytesAndOriginalAbsoluteExpiryWithoutRenewal)
{
    EnablePersistence();
    ASSERT_TRUE(Publish("kept", "result"));
    const auto retention = Retain("kept");
    const auto path = PublishedPath();
    m_store.reset();
    ASSERT_TRUE(std::filesystem::exists(path));
    m_utcNow += 30min;
    m_store = std::make_unique<storage::FileStore>(m_options);
    EXPECT_EQ(m_store->UsedSize(), 6U);
    const auto restoredRetention = m_store->Retention("kept");
    if (!restoredRetention.has_value()) {
        FAIL() << "重启后结果缺少留存元数据";
    }
    EXPECT_EQ(restoredRetention.value().committedAtUtc, retention.committedAtUtc);
    EXPECT_EQ(restoredRetention.value().expiresAtUtc, retention.expiresAtUtc);
    auto read = m_store->Acquire("kept");
    ASSERT_TRUE(std::holds_alternative<storage::FileLease>(read));
    EXPECT_EQ(Read(std::get<storage::FileLease>(read)), "result");
    read = storage::FileFailure{};
    m_store.reset();
    m_utcNow = retention.expiresAtUtc;
    m_store = std::make_unique<storage::FileStore>(m_options);
    EXPECT_FALSE(std::filesystem::exists(path));
    EXPECT_EQ(m_store->UsedSize(), 0U);
    EXPECT_EQ(m_store->EntryCount(), 0U);
}

TEST_F(FileStoreTest, PersistentDirectoryMovePreservesResultIdentityBytesAndExpiry)
{
    EnablePersistence();
    ASSERT_TRUE(Publish("kept", "result"));
    const auto retention = Retain("kept");
    m_store.reset();
    const auto relocated = std::filesystem::path(m_directory.string() + "-relocated");
    std::filesystem::rename(m_directory, relocated);
    m_directory = relocated;
    m_options.directory = relocated;
    m_utcNow += 30min;
    m_store = std::make_unique<storage::FileStore>(m_options);
    const auto restored = m_store->Retention("kept");
    ASSERT_TRUE(restored.has_value());
    if (!restored) {
        return;
    }
    EXPECT_EQ(restored->committedAtUtc, retention.committedAtUtc);
    EXPECT_EQ(restored->expiresAtUtc, retention.expiresAtUtc);
    auto acquired = m_store->Acquire("kept");
    ASSERT_TRUE(std::holds_alternative<storage::FileLease>(acquired));
    EXPECT_EQ(Read(std::get<storage::FileLease>(acquired)), "result");
    EXPECT_EQ(m_store->UsedSize(), 6U);
}

TEST_F(FileStoreTest, PersistentExpiryRefusesNewReadersAndKeepsQuotaThroughExistingLeaseTail)
{
    EnablePersistence();
    ASSERT_TRUE(Publish("kept", "result"));
    const auto retention = Retain("kept");
    const auto path = PublishedPath();
    auto read = m_store->Acquire("kept");
    ASSERT_TRUE(std::holds_alternative<storage::FileLease>(read));
    m_utcNow = retention.expiresAtUtc;
    m_store->SweepExpired();
    EXPECT_TRUE(std::holds_alternative<storage::FileFailure>(m_store->Acquire("kept")));
    EXPECT_EQ(m_store->UsedSize(), 6U);
    EXPECT_TRUE(std::filesystem::exists(path));
    EXPECT_EQ(Read(std::get<storage::FileLease>(read)), "result");
    read = storage::FileFailure{};
    m_store->SweepExpired();
    EXPECT_EQ(m_store->UsedSize(), 0U);
    EXPECT_FALSE(std::filesystem::exists(path));
}

TEST_F(FileStoreTest, PersistentDeleteFailureRetriesAfterPermissionRecoveryWithoutRestart)
{
    EnablePersistence();
    ASSERT_TRUE(Publish("kept", "result"));
    Retain("kept");
    auto read = m_store->Acquire("kept");
    ASSERT_TRUE(std::holds_alternative<storage::FileLease>(read));
    ASSERT_TRUE(m_store->Release("kept"));
    const auto path = PublishedPath();
    ASSERT_EQ(chmod(m_directory.c_str(), 0500), 0);
    read = storage::FileFailure{};
    m_store->SweepExpired();
    EXPECT_EQ(m_store->UsedSize(), 6U);
    EXPECT_TRUE(std::filesystem::exists(path));
    EXPECT_GT(m_store->Snapshot().cleanupFailures, 0U);
    EXPECT_TRUE(m_store->Reserve("new", 1));
    ASSERT_EQ(chmod(m_directory.c_str(), 0700), 0);
    m_store->SweepExpired();
    EXPECT_EQ(m_store->UsedSize(), 0U);
    EXPECT_FALSE(std::filesystem::exists(path));
    EXPECT_FALSE(m_store->Reserve("new", 1));
}

TEST_F(FileStoreTest, PersistentRetentionCommitFailureNeverGrantsDurability)
{
    EnablePersistence();
    ASSERT_TRUE(Publish("candidate", "result"));
    const auto token = m_store->ReservationToken("candidate");
    if (!token.has_value()) {
        FAIL() << "候选结果缺少精确预留身份";
    }
    ASSERT_EQ(chmod(m_directory.c_str(), 0500), 0);
    auto retained = m_store->Retain("candidate", token.value(), 1h);
    ASSERT_EQ(chmod(m_directory.c_str(), 0700), 0);
    ASSERT_TRUE(std::holds_alternative<storage::FileFailure>(retained));
    EXPECT_FALSE(m_store->Retention("candidate"));
    const auto path = PublishedPath();
    m_store.reset();
    EXPECT_FALSE(std::filesystem::exists(path));
    m_store = std::make_unique<storage::FileStore>(m_options);
    EXPECT_EQ(m_store->EntryCount(), 0U);
}

TEST_F(FileStoreTest, PersistentIndexDeleteFailureAfterUnlinkKeepsQuotaAcrossRestartUntilRetrySucceeds)
{
    SqliteConnectionCapture capture;
    EnablePersistence();
    ASSERT_TRUE(Publish("kept", "result"));
    const auto retention = Retain("kept");
    const auto path = PublishedPath();
    // 精确拒绝索引 DELETE；待删 UPDATE、真实 unlink 和目录同步仍正常执行。
    ASSERT_EQ(
        sqlite3_exec(
            capture.database,
            "CREATE TRIGGER deny_result_delete BEFORE DELETE ON results "
            "BEGIN SELECT RAISE(ABORT,'测试拒绝索引删除'); END",
            nullptr, nullptr, nullptr
        ),
        SQLITE_OK
    );
    ASSERT_TRUE(m_store->Release("kept"));
    EXPECT_FALSE(std::filesystem::exists(path));
    EXPECT_EQ(m_store->UsedSize(), 6U);
    EXPECT_EQ(m_store->EntryCount(), 1U);
    EXPECT_TRUE(std::holds_alternative<storage::FileFailure>(m_store->Acquire("kept")));
    EXPECT_TRUE(m_store->Reserve("new", 1));

    m_store.reset();
    // 已持久待删的缺失文件可恢复，容量仍保持到索引 DELETE 真正成功。
    m_store = std::make_unique<storage::FileStore>(m_options);
    EXPECT_EQ(m_store->UsedSize(), 6U);
    EXPECT_EQ(m_store->EntryCount(), 1U);
    const auto restoredRetention = m_store->Retention("kept");
    if (!restoredRetention.has_value()) {
        FAIL() << "重启后待删结果缺少留存元数据";
    }
    EXPECT_EQ(restoredRetention.value().expiresAtUtc, retention.expiresAtUtc);
    ASSERT_EQ(sqlite3_exec(capture.database, "DROP TRIGGER deny_result_delete", nullptr, nullptr, nullptr), SQLITE_OK);
    m_store->SweepExpired();
    EXPECT_EQ(m_store->UsedSize(), 0U);
    EXPECT_EQ(m_store->EntryCount(), 0U);
    EXPECT_FALSE(m_store->Reserve("new", 1));
}

TEST_F(FileStoreTest, PersistentLateTokenCannotPublishRetainOrReleaseAReplacement)
{
    EnablePersistence();
    ASSERT_TRUE(Publish("same", "old"));
    const auto oldToken = m_store->ReservationToken("same");
    if (!oldToken.has_value()) {
        FAIL() << "旧结果缺少精确预留身份";
    }
    ASSERT_TRUE(m_store->Release("same", oldToken.value()));
    ASSERT_FALSE(m_store->Reserve("same", 16));
    EXPECT_TRUE(std::holds_alternative<storage::FileFailure>(m_store->Publish("same", "late", oldToken.value())));
    EXPECT_TRUE(std::holds_alternative<storage::FileFailure>(m_store->Retain("same", oldToken.value(), 1h)));
    EXPECT_FALSE(m_store->Release("same", oldToken.value()));
    ASSERT_TRUE(std::holds_alternative<storage::FilePublication>(m_store->Publish("same", "new")));
    Retain("same");
    m_store.reset();
    m_store = std::make_unique<storage::FileStore>(m_options);
    auto read = m_store->Acquire("same");
    ASSERT_TRUE(std::holds_alternative<storage::FileLease>(read));
    EXPECT_EQ(Read(std::get<storage::FileLease>(read)), "new");
}

TEST_F(FileStoreTest, PersistentRecoveryOverNewByteAndEntryQuotasNeverEvictsUnexpiredFiles)
{
    EnablePersistence();
    ASSERT_TRUE(Publish("first", "123456"));
    Retain("first");
    ASSERT_TRUE(Publish("second", "789", 8));
    Retain("second");
    m_store.reset();
    m_options.maxTotalSize = 5;
    m_options.maxFileSize = 5;
    m_options.maxEntries = 1;
    m_store = std::make_unique<storage::FileStore>(m_options);
    EXPECT_EQ(m_store->UsedSize(), 9U);
    EXPECT_EQ(m_store->EntryCount(), 2U);
    const auto rejected = m_store->Reserve("new", 1);
    if (!rejected.has_value()) {
        FAIL() << "恢复量超过新额度时未拒绝接纳";
    }
    EXPECT_EQ(rejected.value().code, storage::FileCode::kCapacity);
    auto read = m_store->Acquire("first");
    ASSERT_TRUE(std::holds_alternative<storage::FileLease>(read));
    EXPECT_EQ(Read(std::get<storage::FileLease>(read)), "123456");
}

TEST_F(FileStoreTest, PersistentEntryQuotaIncludesZeroByteFiles)
{
    EnablePersistence();
    m_store.reset();
    m_options.maxEntries = 1;
    m_store = std::make_unique<storage::FileStore>(m_options);
    ASSERT_TRUE(Publish("empty", "", 1));
    Retain("empty");
    EXPECT_EQ(m_store->UsedSize(), 0U);
    EXPECT_TRUE(m_store->Reserve("other", 1));
}

TEST_F(FileStoreTest, PersistentMissingIndexOrCorruptionPreservesFilesAndRefusesStartup)
{
    m_store.reset();
    m_options.retentionMode = storage::FileRetentionMode::kPersistent;
    const auto orphan = m_directory / ("Result-" + GenerateUuidV4() + ".bin");
    std::ofstream(orphan) << "unknown";
    EXPECT_THROW(storage::FileStore{m_options}, std::runtime_error);
    EXPECT_TRUE(std::filesystem::exists(orphan));
    EXPECT_FALSE(std::filesystem::exists(m_directory / "results.sqlite3"));
    std::filesystem::remove(orphan);
    m_store = std::make_unique<storage::FileStore>(m_options);
    ASSERT_TRUE(Publish("kept", "result"));
    Retain("kept");
    const auto path = PublishedPath();
    m_store.reset();
    std::ofstream(m_directory / "results.sqlite3", std::ios::trunc) << "damaged index";
    std::ofstream(orphan) << "candidate";
    EXPECT_THROW(storage::FileStore{m_options}, std::runtime_error);
    EXPECT_TRUE(std::filesystem::exists(path));
    EXPECT_TRUE(std::filesystem::exists(orphan));
}

TEST_F(FileStoreTest, PersistentIndexCreationRequiresAnEmptyDirectoryIncludingUnknownFiles)
{
    m_store.reset();
    m_options.retentionMode = storage::FileRetentionMode::kPersistent;
    const auto unknown = m_directory / "legacy-result.dat";
    std::ofstream(unknown) << "legacy";
    EXPECT_THROW(storage::FileStore{m_options}, std::runtime_error);
    EXPECT_TRUE(std::filesystem::exists(unknown));
    EXPECT_FALSE(std::filesystem::exists(m_directory / "results.sqlite3"));
}

TEST_F(FileStoreTest, PersistentValidIndexCleansOnlyUnregisteredCandidates)
{
    EnablePersistence();
    ASSERT_TRUE(Publish("kept", "result"));
    Retain("kept");
    const auto path = PublishedPath();
    m_store.reset();
    const auto orphan = m_directory / ("Result-" + GenerateUuidV4() + ".bin");
    std::ofstream(orphan) << "candidate";
    m_store = std::make_unique<storage::FileStore>(m_options);
    EXPECT_TRUE(std::filesystem::exists(path));
    EXPECT_FALSE(std::filesystem::exists(orphan));
}

TEST_F(FileStoreTest, PersistentRecoveryRejectsMissingOrTruncatedRetainedFilesWithoutErasingIndex)
{
    EnablePersistence();
    ASSERT_TRUE(Publish("kept", "result"));
    Retain("kept");
    const auto path = PublishedPath();
    m_store.reset();
    std::filesystem::resize_file(path, 2);
    EXPECT_THROW(storage::FileStore{m_options}, std::runtime_error);
    EXPECT_TRUE(std::filesystem::exists(path));
    EXPECT_TRUE(std::filesystem::exists(m_directory / "results.sqlite3"));
    std::filesystem::remove(path);
    EXPECT_THROW(storage::FileStore{m_options}, std::runtime_error);
    EXPECT_TRUE(std::filesystem::exists(m_directory / "results.sqlite3"));
}

TEST_F(FileStoreTest, PersistentSigkillRecoversOnlyIndexedCommitAcrossPublicationBoundaries)
{
    m_store.reset();
    for (const int boundary : {0, 1, 2}) {
        auto options = m_options;
        options.directory /= "crash-" + std::to_string(boundary);
        options.retentionMode = storage::FileRetentionMode::kPersistent;
        const auto child = fork();
        ASSERT_GE(child, 0);
        if (child == 0) {
            try {
                storage::FileStore store(options);
                if (store.Reserve("crashed", 16)) {
                    _exit(1);
                }
                auto write = store.BeginWrite("crashed", 6);
                auto* writer = std::get_if<storage::FileWriter>(&write);
                if (!writer || writer->Write("res")) {
                    _exit(2);
                }
                if (boundary >= 1) {
                    if (writer->Write("ult")) {
                        _exit(3);
                    }
                    auto publication = writer->Commit();
                    const auto* published = std::get_if<storage::FilePublication>(&publication);
                    if (!published) {
                        _exit(4);
                    }
                    if (boundary == 2 &&
                        !std::holds_alternative<storage::FileRetention>(store.Retain("crashed", published->token, 1h)
                        )) {
                        _exit(5);
                    }
                }
                kill(getpid(), SIGKILL);
                _exit(6);
            } catch (...) {
                _exit(7);
            }
        }
        int status = 0;
        ASSERT_EQ(waitpid(child, &status, 0), child);
        ASSERT_TRUE(WIFSIGNALED(status));
        ASSERT_EQ(WTERMSIG(status), SIGKILL);
        m_store = std::make_unique<storage::FileStore>(options);
        if (boundary == 2) {
            EXPECT_EQ(m_store->UsedSize(), 6U);
            auto read = m_store->Acquire("crashed");
            ASSERT_TRUE(std::holds_alternative<storage::FileLease>(read));
            EXPECT_EQ(Read(std::get<storage::FileLease>(read)), "result");
        } else {
            EXPECT_EQ(m_store->UsedSize(), 0U);
            EXPECT_EQ(m_store->EntryCount(), 0U);
        }
        m_store.reset();
    }
}

TEST_F(FileStoreTest, PersistentSigkillAfterPendingMarkNeverRestoresNewReadability)
{
    m_store.reset();
    m_options.retentionMode = storage::FileRetentionMode::kPersistent;
    const auto child = fork();
    ASSERT_GE(child, 0);
    if (child == 0) {
        try {
            storage::FileStore store(m_options);
            if (store.Reserve("kept", 16)) {
                _exit(1);
            }
            auto publication = store.Publish("kept", "result");
            const auto* published = std::get_if<storage::FilePublication>(&publication);
            if (!published ||
                !std::holds_alternative<storage::FileRetention>(store.Retain("kept", published->token, 1h))) {
                _exit(2);
            }
            auto activeRead = store.Acquire("kept");
            if (!std::holds_alternative<storage::FileLease>(activeRead) || !store.Release("kept", published->token) ||
                store.UsedSize() != 6 || store.EntryCount() != 1 ||
                !std::holds_alternative<storage::FileFailure>(store.Acquire("kept"))) {
                _exit(3);
            }
            // 活跃租约迫使文件仍在；SIGKILL 发生于待删事务已提交、实际删除尚未开始的精确边界。
            kill(getpid(), SIGKILL);
            _exit(4);
        } catch (...) {
            _exit(5);
        }
    }
    int status = 0;
    ASSERT_EQ(waitpid(child, &status, 0), child);
    ASSERT_TRUE(WIFSIGNALED(status));
    ASSERT_EQ(WTERMSIG(status), SIGKILL);
    ASSERT_FALSE(PublishedPath().empty());
    m_store = std::make_unique<storage::FileStore>(m_options);
    EXPECT_EQ(m_store->UsedSize(), 0U);
    EXPECT_EQ(m_store->EntryCount(), 0U);
    EXPECT_TRUE(PublishedPath().empty());
    EXPECT_TRUE(std::holds_alternative<storage::FileFailure>(m_store->Acquire("kept")));
    EXPECT_FALSE(m_store->Reserve("kept", 16));
}

TEST_F(FileStoreTest, BinaryBytesAndOffsetsRemainExactAfterAtomicPublication)
{
    const std::string data(
        "\0\xff\xfe\x7f"
        "abc\0",
        8
    );
    ASSERT_TRUE(Publish("job-a", data));
    EXPECT_EQ(m_store->UsedSize(), data.size());
    EXPECT_EQ(m_store->Snapshot().reservedSize, 0U);
    auto result = m_store->Acquire("job-a");
    ASSERT_TRUE(std::holds_alternative<storage::FileLease>(result));
    auto& lease = std::get<storage::FileLease>(result);
    EXPECT_EQ(Read(lease), data);
    std::array<char, 3> buffer{};
    std::size_t count = 0;
    std::string error;
    ASSERT_TRUE(lease.Read(1, buffer.data(), buffer.size(), count, error));
    EXPECT_EQ(std::string(buffer.data(), count), data.substr(1, 3));
}

TEST_F(FileStoreTest, ReservationsRejectCapacityBeforeExecutionAndNeverEvictExistingResult)
{
    ASSERT_FALSE(m_store->Reserve("pending", 800));
    EXPECT_EQ(m_store->Snapshot().reservedSize, 800U);
    const auto failure = m_store->Reserve("second", 400);
    ASSERT_TRUE(failure);
    if (failure) {
        EXPECT_EQ(failure->code, storage::FileCode::kCapacity);
    }
    EXPECT_TRUE(m_store->Release("pending"));
    ASSERT_TRUE(Publish("saved", std::string(800, 'x'), 800));
    EXPECT_TRUE(m_store->Reserve("second", 400));
    EXPECT_EQ(m_store->EntryCount(), 1U);
    EXPECT_TRUE(std::holds_alternative<storage::FileLease>(m_store->Acquire("saved")));
}

TEST_F(FileStoreTest, RemovedLogicalEntryKeepsFileAndBytesUntilDownloadEnds)
{
    const std::string data(700, 'a');
    ASSERT_TRUE(Publish("job-a", data, 700));
    const auto path = PublishedPath();
    auto result = m_store->Acquire("job-a");
    ASSERT_TRUE(std::holds_alternative<storage::FileLease>(result));
    {
        auto lease = std::move(std::get<storage::FileLease>(result));
        EXPECT_TRUE(m_store->Release("job-a"));
        EXPECT_EQ(m_store->EntryCount(), 0U);
        EXPECT_EQ(m_store->UsedSize(), data.size());
        EXPECT_TRUE(std::filesystem::exists(path));
        EXPECT_EQ(Read(lease), data);
        EXPECT_TRUE(m_store->Reserve("job-b", 400));
    }
    EXPECT_EQ(m_store->UsedSize(), 0U);
    EXPECT_FALSE(std::filesystem::exists(path));
    EXPECT_FALSE(m_store->Reserve("job-b", 400));
}

TEST_F(FileStoreTest, DownloadsAreBoundedAndReleaseTheirPermit)
{
    ASSERT_TRUE(Publish("job-a", "bytes"));
    auto first = m_store->Acquire("job-a");
    auto second = m_store->Acquire("job-a");
    ASSERT_TRUE(std::holds_alternative<storage::FileLease>(first));
    ASSERT_TRUE(std::holds_alternative<storage::FileLease>(second));
    const auto full = m_store->Acquire("job-a");
    ASSERT_TRUE(std::holds_alternative<storage::FileFailure>(full));
    EXPECT_EQ(std::get<storage::FileFailure>(full).code, storage::FileCode::kCapacity);
    second = storage::FileFailure{};
    EXPECT_TRUE(std::holds_alternative<storage::FileLease>(m_store->Acquire("job-a")));
}

TEST_F(FileStoreTest, OversizedOrFailedWriteReleasesReservationWithoutSuccessfulResult)
{
    ASSERT_FALSE(m_store->Reserve("large", 3));
    EXPECT_TRUE(std::holds_alternative<storage::FileFailure>(m_store->Publish("large", "four")));
    EXPECT_EQ(m_store->UsedSize(), 0U);
    EXPECT_EQ(m_store->EntryCount(), 0U);
    ASSERT_FALSE(m_store->Reserve("denied", 20));
    ASSERT_EQ(chmod(m_directory.c_str(), 0500), 0);
    const auto published = m_store->Publish("denied", "bytes");
    EXPECT_EQ(chmod(m_directory.c_str(), 0700), 0);
    EXPECT_TRUE(std::holds_alternative<storage::FileFailure>(published));
    EXPECT_EQ(m_store->UsedSize(), 0U);
    EXPECT_FALSE(std::holds_alternative<storage::FileLease>(m_store->Acquire("denied")));
}

TEST_F(FileStoreTest, IdentifiersNeverBecomePathsAndReleaseOnlyOwnedFiles)
{
    std::ofstream(m_directory / "user-data") << "keep";
    ASSERT_TRUE(Publish("../../user-data", "bytes"));
    EXPECT_TRUE(m_store->Release("../../user-data"));
    std::ifstream input(m_directory / "user-data");
    std::string value;
    input >> value;
    EXPECT_EQ(value, "keep");
}

TEST_F(FileStoreTest, EmptySuccessfulResultAndNotReadyAreDistinct)
{
    ASSERT_FALSE(m_store->Reserve("empty", 1));
    const auto before = m_store->Acquire("empty");
    ASSERT_TRUE(std::holds_alternative<storage::FileFailure>(before));
    EXPECT_EQ(std::get<storage::FileFailure>(before).code, storage::FileCode::kNotReady);
    ASSERT_TRUE(std::holds_alternative<storage::FilePublication>(m_store->Publish("empty", "")));
    auto result = m_store->Acquire("empty");
    ASSERT_TRUE(std::holds_alternative<storage::FileLease>(result));
    EXPECT_EQ(Read(std::get<storage::FileLease>(result)), "");
    EXPECT_EQ(m_store->UsedSize(), 0U);
}

TEST_F(FileStoreTest, DirectoryOwnerLivesUntilLastDownloadEvenAfterStoreDestruction)
{
    ASSERT_TRUE(Publish("job-a", "bytes"));
    auto result = m_store->Acquire("job-a");
    ASSERT_TRUE(std::holds_alternative<storage::FileLease>(result));
    {
        auto lease = std::move(std::get<storage::FileLease>(result));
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

TEST_F(FileStoreTest, DiskSafetyWatermarkRefusesReservation)
{
    m_store.reset();
    m_options.minFreeSize = std::numeric_limits<std::size_t>::max();
    m_store = std::make_unique<storage::FileStore>(m_options);
    const auto failure = m_store->Reserve("job-a", 100);
    ASSERT_TRUE(failure);
    if (failure) {
        EXPECT_EQ(failure->code, storage::FileCode::kCapacity);
    }
    EXPECT_EQ(m_store->UsedSize(), 0U);
}

TEST_F(FileStoreTest, FileDamageFailsReadingInsteadOfReturningTruncatedSuccess)
{
    ASSERT_TRUE(Publish("job-a", "original"));
    auto result = m_store->Acquire("job-a");
    ASSERT_TRUE(std::holds_alternative<storage::FileLease>(result));
    std::filesystem::resize_file(PublishedPath(), 2);
    std::array<char, 8> buffer{};
    std::size_t count = 0;
    std::string error;
    EXPECT_FALSE(std::get<storage::FileLease>(result).Read(0, buffer.data(), buffer.size(), count, error));
    EXPECT_LT(count, buffer.size());
    EXPECT_FALSE(error.empty());
    std::get<storage::FileLease>(result).MarkReadFailed();
    EXPECT_EQ(m_store->Snapshot().readFailures, 1U);
    EXPECT_EQ(m_store->Snapshot().activeReaders, 1U);
}
TEST_F(FileStoreTest, FailedPhysicalCleanupRetainsQuotaAndStopsNewAdmissionUntilRestart)
{
    ASSERT_TRUE(Publish("saved", "bytes"));
    const auto path = PublishedPath();
    ASSERT_EQ(chmod(m_directory.c_str(), 0500), 0);
    EXPECT_TRUE(m_store->Release("saved"));
    EXPECT_EQ(chmod(m_directory.c_str(), 0700), 0);
    EXPECT_TRUE(std::filesystem::exists(path));
    EXPECT_EQ(m_store->UsedSize(), 5U);
    EXPECT_GT(m_store->Snapshot().cleanupFailures, 0U);
    EXPECT_EQ(m_store->Snapshot().cleanupFailures, 1U);
    const auto rejected = m_store->Reserve("new", 1);
    if (!rejected.has_value()) {
        FAIL() << "物理清理失败后未拒绝接纳";
    }
    EXPECT_EQ(rejected.value().code, storage::FileCode::kStorageError);
    m_store.reset();
    m_store = std::make_unique<storage::FileStore>(m_options);
    EXPECT_FALSE(std::filesystem::exists(path));
    EXPECT_FALSE(m_store->Reserve("new", 1));
}
TEST_F(FileStoreTest, RetainedSmallResultsDoNotExhaustLowFileDescriptorLimit)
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
            for (int index = 0; index < 512; ++index) {
                if (!Publish("saved-" + std::to_string(index), "x", 1)) {
                    _exit(3);
                }
            }
            auto result = m_store->Acquire("saved-511");
            if (!std::holds_alternative<storage::FileLease>(result)) {
                _exit(4);
            }
            char buffer = 0;
            std::size_t read = 0;
            std::string error;
            if (!std::get<storage::FileLease>(result).Read(0, &buffer, 1, read, error) || buffer != 'x' || read != 1) {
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
