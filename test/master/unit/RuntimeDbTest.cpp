/**
 * @file RuntimeDbTest.cpp
 * @brief RuntimeDb 只写运维投影测试
 */

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <unistd.h>

#include <gtest/gtest.h>
#include <sqlite3.h>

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
        const std::int64_t value =
            sqlite3_step(statement) == SQLITE_ROW ? sqlite3_column_int64(statement, 0) : -1;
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

private:
    sqlite3* m_db = nullptr;
};

class RuntimeDbTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_dbPath = std::filesystem::temp_directory_path() /
                   ("dcp_runtime_db_" + std::to_string(getpid()) + ".db");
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

    static WorkerRuntimeRow MakeWorker(const std::string& endpoint, std::uint64_t sequence,
                                       std::uint32_t active = 2, std::uint32_t maximum = 8,
                                       std::string instanceId = "instance-a")
    {
        WorkerRuntimeRow worker;
        worker.endpoint = endpoint;
        worker.instanceId = std::move(instanceId);
        worker.sequence = sequence;
        worker.activeTasks = active;
        worker.maxTasks = maximum;
        return worker;
    }

    static PluginRuntimeRow MakePlugin(std::int64_t pluginId)
    {
        PluginRuntimeRow plugin;
        plugin.instanceId = "instance-" + std::to_string(pluginId);
        plugin.pluginId = pluginId;
        plugin.processId = 1000 + pluginId;
        plugin.rpcEndpoint = "127.0.0.1:" + std::to_string(9000 + pluginId);
        return plugin;
    }

    std::filesystem::path m_dbPath;
};

TEST_F(RuntimeDbTest, InitializeCreatesReadyZeroMeta)
{
    RuntimeDb db(MakeOptions());
    ASSERT_TRUE(db.Initialize(getpid()));
    ASSERT_TRUE(db.IsAvailable());

    ReadOnlyDb reader(m_dbPath);
    ASSERT_TRUE(reader.IsOpen());
    EXPECT_EQ(getpid(), reader.Int64("SELECT owner_pid FROM runtime_meta WHERE singleton=1"));
    EXPECT_EQ("master", reader.Text("SELECT mode FROM runtime_meta WHERE singleton=1"));
    EXPECT_EQ(0, reader.Int64("SELECT ready FROM runtime_meta WHERE singleton=1"));

    db.Close();
    EXPECT_FALSE(db.IsAvailable());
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
    EXPECT_EQ("instance-a",
              reader.Text("SELECT worker_instance_id FROM worker_runtime WHERE worker_endpoint='worker-a'"));
    EXPECT_EQ(1, reader.Int64("SELECT projection_sequence FROM worker_runtime WHERE worker_endpoint='worker-a'"));
    EXPECT_EQ(0, reader.Int64("SELECT active_tasks FROM worker_runtime WHERE worker_endpoint='worker-a'"));
    EXPECT_EQ(0, reader.Int64("SELECT max_tasks FROM worker_runtime WHERE worker_endpoint='worker-a'"));
}

TEST_F(RuntimeDbTest, SnapshotAtomicallyReplacesPluginsAndPreservesPid)
{
    RuntimeDb db(MakeOptions());
    ASSERT_TRUE(db.Initialize(getpid()));
    ASSERT_TRUE(db.ProjectWorker(MakeWorker("worker-a", 1)));
    ASSERT_TRUE(db.ProjectSnapshot(MakeWorker("worker-a", 2), {MakePlugin(1), MakePlugin(2)}));

    {
        ReadOnlyDb reader(m_dbPath);
        EXPECT_EQ("ONLINE", reader.Text("SELECT status FROM worker_runtime WHERE worker_endpoint='worker-a'"));
        EXPECT_EQ(2, reader.Int64("SELECT active_tasks FROM worker_runtime WHERE worker_endpoint='worker-a'"));
        EXPECT_EQ(8, reader.Int64("SELECT max_tasks FROM worker_runtime WHERE worker_endpoint='worker-a'"));
        EXPECT_EQ(2, reader.Int64("SELECT COUNT(*) FROM plugin_runtime WHERE worker_endpoint='worker-a'"));
        EXPECT_EQ(1001, reader.Int64("SELECT process_id FROM plugin_runtime WHERE plugin_id=1"));
    }

    ASSERT_TRUE(db.ProjectSnapshot(MakeWorker("worker-a", 3, 1, 4), {MakePlugin(3)}));
    ReadOnlyDb reader(m_dbPath);
    EXPECT_EQ(1, reader.Int64("SELECT COUNT(*) FROM plugin_runtime WHERE worker_endpoint='worker-a'"));
    EXPECT_EQ(3, reader.Int64("SELECT plugin_id FROM plugin_runtime WHERE worker_endpoint='worker-a'"));
    EXPECT_EQ(1003, reader.Int64("SELECT process_id FROM plugin_runtime WHERE plugin_id=3"));
}

TEST_F(RuntimeDbTest, OfflineMarksWorkerAndPluginsWithoutDeletingHistory)
{
    RuntimeDb db(MakeOptions());
    ASSERT_TRUE(db.Initialize(getpid()));
    ASSERT_TRUE(db.ProjectSnapshot(MakeWorker("worker-a", 1), {MakePlugin(1)}));
    ASSERT_TRUE(db.ProjectOffline(MakeWorker("worker-a", 2)));

    ReadOnlyDb reader(m_dbPath);
    EXPECT_EQ("OFFLINE", reader.Text("SELECT status FROM worker_runtime WHERE worker_endpoint='worker-a'"));
    EXPECT_EQ("UNKNOWN", reader.Text("SELECT status FROM plugin_runtime WHERE plugin_id=1"));
    EXPECT_EQ(0, reader.Int64("SELECT active_tasks FROM worker_runtime WHERE worker_endpoint='worker-a'"));
}

TEST_F(RuntimeDbTest, RestartRemovesStaleProjection)
{
    {
        RuntimeDb first(MakeOptions());
        ASSERT_TRUE(first.Initialize(getpid()));
        ASSERT_TRUE(first.ProjectSnapshot(MakeWorker("worker-old", 1), {MakePlugin(1)}));
        ASSERT_TRUE(first.SetReady(true));
    }

    RuntimeDb second(MakeOptions());
    ASSERT_TRUE(second.Initialize(getpid()));
    ReadOnlyDb reader(m_dbPath);
    EXPECT_EQ(0, reader.Int64("SELECT ready FROM runtime_meta WHERE singleton=1"));
    EXPECT_EQ(0, reader.Int64("SELECT COUNT(*) FROM worker_runtime"));
    EXPECT_EQ(0, reader.Int64("SELECT COUNT(*) FROM plugin_runtime"));
}

TEST_F(RuntimeDbTest, ConcurrentSnapshotsRemainWholeTransactions)
{
    RuntimeDb db(MakeOptions());
    ASSERT_TRUE(db.Initialize(getpid()));
    ASSERT_TRUE(db.ProjectWorker(MakeWorker("worker-a", 1)));

    std::atomic<bool> allSucceeded{true};
    std::vector<std::thread> threads;
    for (std::int64_t id = 1; id <= 8; ++id) {
        threads.emplace_back([&, id]() {
            if (!db.ProjectSnapshot(MakeWorker("worker-a", static_cast<std::uint64_t>(id + 1),
                                                 static_cast<std::uint32_t>(id), 16),
                                    {MakePlugin(id)})) {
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
    EXPECT_EQ(8, reader.Int64("SELECT plugin_id FROM plugin_runtime WHERE worker_endpoint='worker-a'"));
    EXPECT_EQ(8, reader.Int64("SELECT active_tasks FROM worker_runtime WHERE worker_endpoint='worker-a'"));
    EXPECT_EQ(9, reader.Int64("SELECT projection_sequence FROM worker_runtime WHERE worker_endpoint='worker-a'"));
    EXPECT_EQ(9, reader.Int64("SELECT projection_sequence FROM plugin_runtime WHERE worker_endpoint='worker-a'"));
}

TEST_F(RuntimeDbTest, StaleWritesCannotOverwriteNewerWorkerOrPluginProjection)
{
    RuntimeDb db(MakeOptions());
    ASSERT_TRUE(db.Initialize(getpid()));

    PluginRuntimeRow plugin = MakePlugin(7);
    ASSERT_TRUE(db.ProjectSnapshot(MakeWorker("worker-new", 20, 3, 8, "instance-new"), {plugin}));

    // 模拟先产生但后到达的旧 Worker 快照；同一 Plugin 实例不得被搬回旧 Worker。
    ASSERT_TRUE(db.ProjectSnapshot(MakeWorker("worker-old", 10, 1, 8, "instance-old"), {plugin}));
    ASSERT_TRUE(db.ProjectOffline(MakeWorker("worker-new", 19, 0, 0, "instance-new")));

    ReadOnlyDb reader(m_dbPath);
    EXPECT_EQ("ONLINE", reader.Text("SELECT status FROM worker_runtime WHERE worker_endpoint='worker-new'"));
    EXPECT_EQ(20, reader.Int64(
                      "SELECT projection_sequence FROM worker_runtime WHERE worker_endpoint='worker-new'"));
    EXPECT_EQ("worker-new", reader.Text("SELECT worker_endpoint FROM plugin_runtime WHERE instance_id='instance-7'"));
    EXPECT_EQ("RUNNING", reader.Text("SELECT status FROM plugin_runtime WHERE instance_id='instance-7'"));
    EXPECT_EQ(20, reader.Int64(
                      "SELECT projection_sequence FROM plugin_runtime WHERE instance_id='instance-7'"));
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
    const auto parentFile = std::filesystem::temp_directory_path() /
                            ("dcp_runtime_parent_" + std::to_string(getpid()));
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
    EXPECT_FALSE(db.ProjectSnapshot(MakeWorker("worker-a", 2), {}));
    EXPECT_FALSE(db.ProjectOffline(MakeWorker("worker-a", 2)));

    std::filesystem::remove(parentFile);
}

}  // namespace
}  // namespace dcp
