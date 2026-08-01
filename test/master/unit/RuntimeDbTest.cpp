/**
 * @file RuntimeDbTest.cpp
 * @brief RuntimeDb 单元测试
 *
 * 验证 SQLite 运维投影的初始化、UPSERT、离线标记和查询。
 */

#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

#include <unistd.h>

#include <gtest/gtest.h>

#include "Runtime/RuntimeDb.h"

namespace dcp {
namespace {

class RuntimeDbTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_dbPath = std::filesystem::temp_directory_path() / "dcp_test_runtime_db.db";
        std::filesystem::remove(m_dbPath);
    }

    void TearDown() override
    {
        std::filesystem::remove(m_dbPath);
    }

    RuntimeDbOptions MakeOptions() const
    {
        RuntimeDbOptions options;
        options.dbPath = m_dbPath;
        options.mode = "master";
        return options;
    }

    WorkerRuntimeRow MakeWorker(const std::string& endpoint, const std::string& status = "ONLINE")
    {
        WorkerRuntimeRow worker;
        worker.workerEndpoint = endpoint;
        worker.status = status;
        worker.activeTasks = 2;
        worker.maxTasks = 8;
        return worker;
    }

    PluginRuntimeRow MakePlugin(const std::string& workerEndpoint, std::int64_t pluginId)
    {
        PluginRuntimeRow plugin;
        plugin.instanceId = "instance-" + std::to_string(pluginId);
        plugin.pluginId = pluginId;
        plugin.processId = 1000 + pluginId;
        plugin.status = "RUNNING";
        plugin.workerEndpoint = workerEndpoint;
        plugin.rpcEndpoint = workerEndpoint + "/plugin/" + std::to_string(pluginId);
        return plugin;
    }

    std::filesystem::path m_dbPath;
};

TEST_F(RuntimeDbTest, InitializeCreatesDatabaseAndSchema)
{
    RuntimeDb db(MakeOptions());
    ASSERT_TRUE(db.Initialize(getpid()));
    EXPECT_TRUE(db.IsAvailable());
    EXPECT_TRUE(std::filesystem::exists(m_dbPath));
    db.Close();
    EXPECT_FALSE(db.IsAvailable());
}

TEST_F(RuntimeDbTest, UpsertWorkerSnapshotAndQuery)
{
    RuntimeDb db(MakeOptions());
    ASSERT_TRUE(db.Initialize(getpid()));

    const auto worker = MakeWorker("127.0.0.1:9000");
    std::vector<PluginRuntimeRow> plugins = {MakePlugin("127.0.0.1:9000", 1), MakePlugin("127.0.0.1:9000", 2)};
    ASSERT_TRUE(db.UpsertWorkerSnapshot(worker, plugins));

    const auto workers = db.QueryWorkers();
    ASSERT_EQ(1U, workers.size());
    EXPECT_EQ("127.0.0.1:9000", workers[0].workerEndpoint);
    EXPECT_EQ("ONLINE", workers[0].status);
    EXPECT_EQ(2, workers[0].activeTasks);
    EXPECT_EQ(8, workers[0].maxTasks);

    const auto queriedPlugins = db.QueryPlugins("127.0.0.1:9000");
    ASSERT_EQ(2U, queriedPlugins.size());
    EXPECT_EQ(1, queriedPlugins[0].pluginId);
    EXPECT_EQ(2, queriedPlugins[1].pluginId);
    db.Close();
}

TEST_F(RuntimeDbTest, UpsertReplacesExistingPlugins)
{
    RuntimeDb db(MakeOptions());
    ASSERT_TRUE(db.Initialize(getpid()));

    const auto worker = MakeWorker("127.0.0.1:9000");
    std::vector<PluginRuntimeRow> plugins1 = {MakePlugin("127.0.0.1:9000", 1), MakePlugin("127.0.0.1:9000", 2)};
    ASSERT_TRUE(db.UpsertWorkerSnapshot(worker, plugins1));

    std::vector<PluginRuntimeRow> plugins2 = {MakePlugin("127.0.0.1:9000", 3)};
    ASSERT_TRUE(db.UpsertWorkerSnapshot(worker, plugins2));

    const auto queriedPlugins = db.QueryPlugins("127.0.0.1:9000");
    ASSERT_EQ(1U, queriedPlugins.size());
    EXPECT_EQ(3, queriedPlugins[0].pluginId);
    db.Close();
}

TEST_F(RuntimeDbTest, MarkWorkerOfflineSetsStatus)
{
    RuntimeDb db(MakeOptions());
    ASSERT_TRUE(db.Initialize(getpid()));

    const auto worker = MakeWorker("127.0.0.1:9000");
    std::vector<PluginRuntimeRow> plugins = {MakePlugin("127.0.0.1:9000", 1)};
    ASSERT_TRUE(db.UpsertWorkerSnapshot(worker, plugins));
    ASSERT_TRUE(db.MarkWorkerOffline("127.0.0.1:9000"));

    const auto workers = db.QueryWorkers();
    ASSERT_EQ(1U, workers.size());
    EXPECT_EQ("OFFLINE", workers[0].status);

    const auto queriedPlugins = db.QueryPlugins("127.0.0.1:9000");
    ASSERT_EQ(1U, queriedPlugins.size());
    EXPECT_EQ("UNKNOWN", queriedPlugins[0].status);
    db.Close();
}

TEST_F(RuntimeDbTest, MultipleWorkersTrackedIndependently)
{
    RuntimeDb db(MakeOptions());
    ASSERT_TRUE(db.Initialize(getpid()));

    const auto worker1 = MakeWorker("127.0.0.1:9001");
    const auto worker2 = MakeWorker("127.0.0.1:9002");
    ASSERT_TRUE(db.UpsertWorkerSnapshot(worker1, {MakePlugin("127.0.0.1:9001", 1)}));
    ASSERT_TRUE(db.UpsertWorkerSnapshot(worker2, {MakePlugin("127.0.0.1:9002", 2)}));

    ASSERT_TRUE(db.MarkWorkerOffline("127.0.0.1:9001"));

    const auto workers = db.QueryWorkers();
    ASSERT_EQ(2U, workers.size());

    // 验证 worker1 离线，worker2 仍在线
    for (const auto& w : workers) {
        if (w.workerEndpoint == "127.0.0.1:9001") {
            EXPECT_EQ("OFFLINE", w.status);
        } else {
            EXPECT_EQ("ONLINE", w.status);
        }
    }
    db.Close();
}

TEST_F(RuntimeDbTest, QueryEmptyDatabaseReturnsEmpty)
{
    RuntimeDb db(MakeOptions());
    ASSERT_TRUE(db.Initialize(getpid()));

    EXPECT_TRUE(db.QueryWorkers().empty());
    EXPECT_TRUE(db.QueryPlugins("nonexistent").empty());
    db.Close();
}

TEST_F(RuntimeDbTest, OperationsAfterCloseReturnGracefully)
{
    RuntimeDb db(MakeOptions());
    ASSERT_TRUE(db.Initialize(getpid()));
    db.Close();

    EXPECT_FALSE(db.IsAvailable());
    EXPECT_FALSE(db.UpsertWorkerSnapshot(MakeWorker("x"), {}));
    EXPECT_FALSE(db.MarkWorkerOffline("x"));
    EXPECT_TRUE(db.QueryWorkers().empty());
}

}  // namespace
}  // namespace dcp
