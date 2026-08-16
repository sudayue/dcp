/**
 * @file RuntimeDbTest.cpp
 * @brief RuntimeDb 只写运维投影测试（C09.1-03 schema v3 逻辑投影）
 */

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <unistd.h>

#include <gtest/gtest.h>
#include <sqlite3.h>

#include "Plugin/PluginIdentity.h"
#include "Runtime/RuntimeDb.h"

namespace dcp {
namespace {

class ReadOnlyDb final
{
public:
    explicit ReadOnlyDb(const std::filesystem::path& path)
    {
        if (sqlite3_open_v2(path.c_str(), &m_db, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK) {
            if (m_db != nullptr) {
                sqlite3_close(m_db);
                m_db = nullptr;
            }
        }
    }

    ~ReadOnlyDb()
    {
        if (m_db != nullptr) {
            sqlite3_close(m_db);
        }
    }

    bool IsOpen() const { return m_db != nullptr; }

    std::int64_t Int64(const std::string& sql) const
    {
        sqlite3_stmt* statement = nullptr;
        if (m_db == nullptr || sqlite3_prepare_v2(m_db, sql.c_str(), -1, &statement, nullptr) != SQLITE_OK) {
            return -1;
        }
        const std::int64_t value = sqlite3_step(statement) == SQLITE_ROW ? sqlite3_column_int64(statement, 0) : -1;
        sqlite3_finalize(statement);
        return value;
    }

    std::string Text(const std::string& sql) const
    {
        sqlite3_stmt* statement = nullptr;
        if (m_db == nullptr || sqlite3_prepare_v2(m_db, sql.c_str(), -1, &statement, nullptr) != SQLITE_OK) {
            return {};
        }
        std::string value;
        if (sqlite3_step(statement) == SQLITE_ROW) {
            const auto* text = sqlite3_column_text(statement, 0);
            if (text != nullptr) {
                value = reinterpret_cast<const char*>(text);
            }
        }
        sqlite3_finalize(statement);
        return value;
    }

    std::vector<std::string> ColumnNames(const std::string& table) const
    {
        std::vector<std::string> columns;
        sqlite3_stmt* statement = nullptr;
        const std::string query = "PRAGMA table_info(" + table + ")";
        if (m_db == nullptr || sqlite3_prepare_v2(m_db, query.c_str(), -1, &statement, nullptr) != SQLITE_OK) {
            return columns;
        }
        while (sqlite3_step(statement) == SQLITE_ROW) {
            const auto* name = sqlite3_column_text(statement, 1);
            if (name != nullptr) {
                columns.emplace_back(reinterpret_cast<const char*>(name));
            }
        }
        sqlite3_finalize(statement);
        return columns;
    }

private:
    sqlite3* m_db = nullptr;
};

class RuntimeDbTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_dbPath = std::filesystem::temp_directory_path() / ("dcp_runtime_db_" + std::to_string(getpid()) + ".db");
        RemoveFiles();
    }

    void TearDown() override { RemoveFiles(); }

    void RemoveFiles()
    {
        std::error_code error;
        std::filesystem::remove(m_dbPath, error);
        std::filesystem::remove(m_dbPath.string() + "-wal", error);
        std::filesystem::remove(m_dbPath.string() + "-shm", error);
    }

    RuntimeDbOptions MakeOptions(std::string mode = "master") const
    {
        RuntimeDbOptions options;
        options.dbPath = m_dbPath;
        options.mode = std::move(mode);
        return options;
    }

    static WorkerRuntimeRow MakeWorker(const std::string& endpoint, std::uint64_t sequence)
    {
        return {endpoint, sequence};
    }

    static PluginRuntimeRow MakePlugin(std::int64_t id, std::string subtype = "acoustic")
    {
        PluginRuntimeRow plugin;
        plugin.type = PluginType::kModel;
        plugin.subtype = std::move(subtype);
        plugin.id = id;
        plugin.name = "模型" + std::to_string(id);
        return plugin;
    }

    std::filesystem::path m_dbPath;
};

TEST_F(RuntimeDbTest, InitializeCreatesReadyZeroMetaWithVersionThree)
{
    RuntimeDb db(MakeOptions());
    ASSERT_TRUE(db.Initialize(getpid()));
    ASSERT_TRUE(db.IsAvailable());

    ReadOnlyDb reader(m_dbPath);
    ASSERT_TRUE(reader.IsOpen());
    EXPECT_EQ(3, reader.Int64("PRAGMA user_version"));
    EXPECT_EQ(getpid(), reader.Int64("SELECT owner_pid FROM runtime_meta WHERE singleton=1"));
    EXPECT_EQ("master", reader.Text("SELECT mode FROM runtime_meta WHERE singleton=1"));
    EXPECT_EQ(0, reader.Int64("SELECT ready FROM runtime_meta WHERE singleton=1"));

    db.Close();
    EXPECT_FALSE(db.IsAvailable());
}

TEST_F(RuntimeDbTest, SchemaV3ColumnsAreFrozenAndLogical)
{
    RuntimeDb db(MakeOptions());
    ASSERT_TRUE(db.Initialize(getpid()));

    ReadOnlyDb reader(m_dbPath);
    const auto workerColumns = reader.ColumnNames("worker_runtime");
    const auto pluginColumns = reader.ColumnNames("plugin_runtime");
    EXPECT_EQ((std::set<std::string>{"worker_endpoint", "projection_sequence", "status"}),
              std::set(workerColumns.begin(), workerColumns.end()));
    EXPECT_EQ((std::set<std::string>{"worker_endpoint", "type", "subtype", "id", "name"}),
              std::set(pluginColumns.begin(), pluginColumns.end()));
}

TEST_F(RuntimeDbTest, ReadyLifecycleIsExplicitAndIdempotent)
{
    RuntimeDb db(MakeOptions("standalone"));
    ASSERT_TRUE(db.Initialize(getpid()));

    ASSERT_TRUE(db.SetReady(true));
    EXPECT_EQ(1, ReadOnlyDb(m_dbPath).Int64("SELECT ready FROM runtime_meta WHERE singleton=1"));
    ASSERT_TRUE(db.SetReady(true));
    ASSERT_TRUE(db.SetReady(false));
    EXPECT_EQ(0, ReadOnlyDb(m_dbPath).Int64("SELECT ready FROM runtime_meta WHERE singleton=1"));
    ASSERT_TRUE(db.SetReady(false));
}

TEST_F(RuntimeDbTest, RegistrationCreatesOfflineWorker)
{
    RuntimeDb db(MakeOptions());
    ASSERT_TRUE(db.Initialize(getpid()));
    ASSERT_TRUE(db.ProjectWorker(MakeWorker("worker-a", 1)));

    ReadOnlyDb reader(m_dbPath);
    EXPECT_EQ("OFFLINE", reader.Text("SELECT status FROM worker_runtime WHERE worker_endpoint='worker-a'"));
    EXPECT_EQ(1, reader.Int64("SELECT projection_sequence FROM worker_runtime WHERE worker_endpoint='worker-a'"));
}

TEST_F(RuntimeDbTest, ProjectPluginsReplacesFullLogicalSet)
{
    RuntimeDb db(MakeOptions());
    ASSERT_TRUE(db.Initialize(getpid()));
    ASSERT_TRUE(db.ProjectWorker(MakeWorker("worker-a", 1)));
    ASSERT_TRUE(db.ProjectPlugins(MakeWorker("worker-a", 2), {MakePlugin(1), MakePlugin(2)}));

    {
        ReadOnlyDb reader(m_dbPath);
        EXPECT_EQ("ONLINE", reader.Text("SELECT status FROM worker_runtime WHERE worker_endpoint='worker-a'"));
        EXPECT_EQ(2, reader.Int64("SELECT projection_sequence FROM worker_runtime WHERE worker_endpoint='worker-a'"));
        EXPECT_EQ(2, reader.Int64("SELECT COUNT(*) FROM plugin_runtime WHERE worker_endpoint='worker-a'"));
        EXPECT_EQ("model", reader.Text("SELECT type FROM plugin_runtime WHERE id=1"));
        EXPECT_EQ("acoustic", reader.Text("SELECT subtype FROM plugin_runtime WHERE id=1"));
        EXPECT_EQ("模型1", reader.Text("SELECT name FROM plugin_runtime WHERE id=1"));
    }

    ASSERT_TRUE(db.ProjectPlugins(MakeWorker("worker-a", 3), {MakePlugin(3)}));
    ReadOnlyDb reader(m_dbPath);
    EXPECT_EQ(1, reader.Int64("SELECT COUNT(*) FROM plugin_runtime WHERE worker_endpoint='worker-a'"));
    EXPECT_EQ(3, reader.Int64("SELECT id FROM plugin_runtime WHERE worker_endpoint='worker-a'"));
}

TEST_F(RuntimeDbTest, StaleSequenceProjectionIsNoOp)
{
    RuntimeDb db(MakeOptions());
    ASSERT_TRUE(db.Initialize(getpid()));
    ASSERT_TRUE(db.ProjectPlugins(MakeWorker("worker-a", 2), {MakePlugin(1)}));

    ASSERT_TRUE(db.ProjectPlugins(MakeWorker("worker-a", 1), {MakePlugin(9)}));

    ReadOnlyDb reader(m_dbPath);
    EXPECT_EQ("ONLINE", reader.Text("SELECT status FROM worker_runtime WHERE worker_endpoint='worker-a'"));
    EXPECT_EQ(2, reader.Int64("SELECT projection_sequence FROM worker_runtime WHERE worker_endpoint='worker-a'"));
    EXPECT_EQ(1, reader.Int64("SELECT COUNT(*) FROM plugin_runtime WHERE worker_endpoint='worker-a'"));
    EXPECT_EQ(1, reader.Int64("SELECT id FROM plugin_runtime WHERE worker_endpoint='worker-a'"));
}

TEST_F(RuntimeDbTest, ProjectOfflineKeepsWorkerRowAndDeletesPluginRows)
{
    RuntimeDb db(MakeOptions());
    ASSERT_TRUE(db.Initialize(getpid()));
    ASSERT_TRUE(db.ProjectPlugins(MakeWorker("worker-a", 1), {MakePlugin(1)}));
    ASSERT_TRUE(db.ProjectOffline(MakeWorker("worker-a", 2)));

    ReadOnlyDb reader(m_dbPath);
    EXPECT_EQ("OFFLINE", reader.Text("SELECT status FROM worker_runtime WHERE worker_endpoint='worker-a'"));
    EXPECT_EQ(2, reader.Int64("SELECT projection_sequence FROM worker_runtime WHERE worker_endpoint='worker-a'"));
    EXPECT_EQ(0, reader.Int64("SELECT COUNT(*) FROM plugin_runtime WHERE worker_endpoint='worker-a'"));

    // 旧 sequence 的 offline 不得复活或写入任何内容。
    ASSERT_TRUE(db.ProjectOffline(MakeWorker("worker-a", 1)));
    EXPECT_EQ("OFFLINE", reader.Text("SELECT status FROM worker_runtime WHERE worker_endpoint='worker-a'"));
    EXPECT_EQ(0, reader.Int64("SELECT COUNT(*) FROM plugin_runtime WHERE worker_endpoint='worker-a'"));
}

TEST_F(RuntimeDbTest, PluginTypeTextUsesUnifiedMapping)
{
    RuntimeDb db(MakeOptions());
    ASSERT_TRUE(db.Initialize(getpid()));

    PluginRuntimeRow host = MakePlugin(7, "");
    host.type = PluginType::kHost;
    host.subtype = "";
    ASSERT_TRUE(db.ProjectPlugins(MakeWorker("worker-a", 1), {MakePlugin(1), host}));

    ReadOnlyDb reader(m_dbPath);
    EXPECT_EQ("model", reader.Text("SELECT type FROM plugin_runtime WHERE id=1"));
    EXPECT_EQ("host", reader.Text("SELECT type FROM plugin_runtime WHERE id=7"));
    EXPECT_EQ(PluginType::kModel, ParsePluginType("model").value());
    EXPECT_EQ(PluginType::kHost, ParsePluginType("host").value());
    EXPECT_EQ(reader.Text("SELECT type FROM plugin_runtime WHERE id=1"), PluginTypeName(PluginType::kModel));
}

TEST_F(RuntimeDbTest, RestartRemovesStaleProjection)
{
    {
        RuntimeDb first(MakeOptions());
        ASSERT_TRUE(first.Initialize(getpid()));
        ASSERT_TRUE(first.ProjectPlugins(MakeWorker("worker-old", 1), {MakePlugin(1)}));
        ASSERT_TRUE(first.SetReady(true));
    }

    RuntimeDb second(MakeOptions());
    ASSERT_TRUE(second.Initialize(getpid()));
    ReadOnlyDb reader(m_dbPath);
    EXPECT_EQ(0, reader.Int64("SELECT ready FROM runtime_meta WHERE singleton=1"));
    EXPECT_EQ(0, reader.Int64("SELECT COUNT(*) FROM worker_runtime"));
    EXPECT_EQ(0, reader.Int64("SELECT COUNT(*) FROM plugin_runtime"));
}

TEST_F(RuntimeDbTest, ConcurrentProjectionsRemainWholeTransactions)
{
    RuntimeDb db(MakeOptions());
    ASSERT_TRUE(db.Initialize(getpid()));
    ASSERT_TRUE(db.ProjectWorker(MakeWorker("worker-a", 1)));

    std::atomic<bool> allSucceeded{true};
    std::vector<std::thread> threads;
    for (std::int64_t id = 1; id <= 8; ++id) {
        threads.emplace_back([&, id]() {
            if (!db.ProjectPlugins(MakeWorker("worker-a", static_cast<std::uint64_t>(id + 1)), {MakePlugin(id)})) {
                allSucceeded.store(false, std::memory_order_release);
            }
        });
    }
    for (auto& thread : threads) {
        thread.join();
    }

    EXPECT_TRUE(allSucceeded.load(std::memory_order_acquire));
    ReadOnlyDb reader(m_dbPath);
    EXPECT_EQ(1, reader.Int64("SELECT COUNT(*) FROM plugin_runtime WHERE worker_endpoint='worker-a'"));
    EXPECT_EQ(8, reader.Int64("SELECT id FROM plugin_runtime WHERE worker_endpoint='worker-a'"));
    EXPECT_EQ(9, reader.Int64("SELECT projection_sequence FROM worker_runtime WHERE worker_endpoint='worker-a'"));
}

TEST_F(RuntimeDbTest, LegacySnapshotCannotOverwriteNewerV2Projection)
{
    RuntimeDb db(MakeOptions());
    ASSERT_TRUE(db.Initialize(getpid()));
    ASSERT_TRUE(db.ProjectPlugins(MakeWorker("worker-a", 20), {MakePlugin(7)}));

    ASSERT_TRUE(db.ProjectLegacySnapshot(MakeWorker("worker-a", 19)));

    ReadOnlyDb reader(m_dbPath);
    EXPECT_EQ("ONLINE", reader.Text("SELECT status FROM worker_runtime WHERE worker_endpoint='worker-a'"));
    EXPECT_EQ(20, reader.Int64("SELECT projection_sequence FROM worker_runtime WHERE worker_endpoint='worker-a'"));
    EXPECT_EQ(7, reader.Int64("SELECT id FROM plugin_runtime WHERE worker_endpoint='worker-a'"));
}

TEST_F(RuntimeDbTest, WriteFailureDisablesProjectionWithoutThrowing)
{
    RuntimeDb db(MakeOptions());
    ASSERT_TRUE(db.Initialize(getpid()));

    sqlite3* blocker = nullptr;
    ASSERT_EQ(SQLITE_OK, sqlite3_open(m_dbPath.c_str(), &blocker));
    ASSERT_EQ(SQLITE_OK, sqlite3_exec(blocker, "BEGIN EXCLUSIVE", nullptr, nullptr, nullptr));

    EXPECT_FALSE(db.ProjectWorker(MakeWorker("worker-a", 1)));
    EXPECT_FALSE(db.IsAvailable());

    sqlite3_exec(blocker, "ROLLBACK", nullptr, nullptr, nullptr);
    sqlite3_close(blocker);
    EXPECT_FALSE(db.ProjectOffline(MakeWorker("worker-a", 2)));
}

TEST_F(RuntimeDbTest, OpenFailureAndOperationsAfterCloseAreSafe)
{
    const auto parentFile = std::filesystem::temp_directory_path() / ("dcp_runtime_parent_" + std::to_string(getpid()));
    {
        std::ofstream output(parentFile);
        output << "not a directory";
    }

    RuntimeDbOptions invalid;
    invalid.dbPath = parentFile / "runtime.db";
    RuntimeDb failed(std::move(invalid));
    EXPECT_FALSE(failed.Initialize(getpid()));
    EXPECT_FALSE(failed.IsAvailable());

    RuntimeDb db(MakeOptions());
    ASSERT_TRUE(db.Initialize(getpid()));
    db.Close();
    EXPECT_FALSE(db.SetReady(true));
    EXPECT_FALSE(db.ProjectWorker(MakeWorker("worker-a", 1)));
    EXPECT_FALSE(db.ProjectPlugins(MakeWorker("worker-a", 2), {MakePlugin(1)}));
    EXPECT_FALSE(db.ProjectOffline(MakeWorker("worker-a", 2)));

    std::filesystem::remove(parentFile);
}

}  // namespace
}  // namespace dcp
