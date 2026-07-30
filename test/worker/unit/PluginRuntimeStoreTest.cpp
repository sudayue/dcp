#include <atomic>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>
#include <sqlite3.h>

#include "Plugin/Store/PluginRuntimeStore.h"

namespace dcp {
namespace {

namespace fs = std::filesystem;

class PluginRuntimeStoreTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_tempDirectory = fs::temp_directory_path() / "dcp_plugin_metadata_store_test";
        fs::remove_all(m_tempDirectory);
        fs::create_directories(m_tempDirectory);
        m_databasePath = (m_tempDirectory / "plugin_runtime.db").string();
    }

    void TearDown() override { fs::remove_all(m_tempDirectory); }

    PluginMetadata MakeMetadata(const std::string& routeKey) const
    {
        PluginMetadata metadata;
        metadata.instanceId = routeKey + "-instance";
        metadata.routeKey = routeKey;
        metadata.pluginId = 7;
        metadata.rpcEndpoint = "127.0.0.1:9001";
        metadata.pluginVersion = "1.2.3";
        metadata.metadataDigest = "digest";
        metadata.modelInfoJson = R"({"name":"模型"})";
        metadata.algorithms = {"calculate", "quoted\"algorithm"};
        metadata.pluginType = "model";
        return metadata;
    }

    fs::path m_tempDirectory;
    std::string m_databasePath;
};

TEST_F(PluginRuntimeStoreTest, InitializesSchemaAndRoundTripsJsonSafely)
{
    PluginRuntimeStore store;
    ASSERT_TRUE(store.Open(m_databasePath));
    EXPECT_EQ(3, store.SchemaVersion());
    ASSERT_TRUE(store.Upsert(MakeMetadata("plugin-a")));

    const auto plugins = store.List();
    ASSERT_EQ(1U, plugins.size());
    EXPECT_EQ("plugin-a-instance", plugins[0].instanceId);
    EXPECT_EQ("plugin-a", plugins[0].routeKey);
    EXPECT_EQ("127.0.0.1:9001", plugins[0].rpcEndpoint);
    EXPECT_EQ("digest", plugins[0].metadataDigest);
    EXPECT_EQ((std::vector<std::string>{"calculate", "quoted\"algorithm"}), plugins[0].algorithms);
}

TEST_F(PluginRuntimeStoreTest, CorruptAlgorithmsJsonDoesNotEscapeAsException)
{
    PluginRuntimeStore store;
    ASSERT_TRUE(store.Open(m_databasePath));
    ASSERT_TRUE(store.Upsert(MakeMetadata("plugin-a")));

    sqlite3* database = nullptr;
    ASSERT_EQ(SQLITE_OK, sqlite3_open(m_databasePath.c_str(), &database));
    ASSERT_EQ(SQLITE_OK, sqlite3_exec(database, "UPDATE plugin_runtime SET algorithms_json = '{broken'", nullptr,
                                      nullptr, nullptr));
    sqlite3_close(database);

    std::vector<PluginMetadata> plugins;
    EXPECT_NO_THROW(plugins = store.List());
    ASSERT_EQ(1U, plugins.size());
    EXPECT_TRUE(plugins[0].algorithms.empty());
}

TEST_F(PluginRuntimeStoreTest, RejectsDatabaseFromNewerSchema)
{
    sqlite3* database = nullptr;
    ASSERT_EQ(SQLITE_OK, sqlite3_open(m_databasePath.c_str(), &database));
    ASSERT_EQ(SQLITE_OK, sqlite3_exec(database, "PRAGMA user_version = 99", nullptr, nullptr, nullptr));
    sqlite3_close(database);

    PluginRuntimeStore store;
    EXPECT_FALSE(store.Open(m_databasePath));
}

TEST_F(PluginRuntimeStoreTest, ResetsLegacyUnversionedDatabase)
{
    sqlite3* database = nullptr;
    ASSERT_EQ(SQLITE_OK, sqlite3_open(m_databasePath.c_str(), &database));
    const char* createSql =
        "CREATE TABLE plugins (plugin_id TEXT PRIMARY KEY, port INTEGER NOT NULL, "
        "plugin_version TEXT NOT NULL DEFAULT '1.0', "
        "catalog"
        "_id INTEGER NOT NULL DEFAULT -1, "
        "model_info_json TEXT NOT NULL DEFAULT '', algorithms TEXT NOT NULL DEFAULT '[]', "
        "type TEXT NOT NULL DEFAULT '', updated_at TEXT NOT NULL DEFAULT (datetime('now')));"
        "INSERT INTO plugins(plugin_id, port, algorithms) VALUES('legacy-plugin', 9001, '[\"legacy\"]');";
    ASSERT_EQ(SQLITE_OK, sqlite3_exec(database, createSql, nullptr, nullptr, nullptr));
    sqlite3_close(database);

    // schema v3 硬切：旧 plugins 表直接重建，历史行不保留，运行期由插件注册重填
    PluginRuntimeStore store;
    ASSERT_TRUE(store.Open(m_databasePath));
    EXPECT_EQ(3, store.SchemaVersion());
    EXPECT_TRUE(store.List().empty());
}

TEST_F(PluginRuntimeStoreTest, DatabasePathThatIsDirectoryFailsCleanly)
{
    PluginRuntimeStore store;
    EXPECT_FALSE(store.Open(m_tempDirectory.string()));
    EXPECT_FALSE(store.LastError().empty());
    EXPECT_EQ(1U, store.FailureCount());
}

TEST_F(PluginRuntimeStoreTest, RejectedWritesAreReportedByErrorAndMetric)
{
    PluginRuntimeStore store;

    EXPECT_FALSE(store.Upsert(MakeMetadata("plugin-a")));
    EXPECT_FALSE(store.Remove("plugin-a-instance"));
    EXPECT_EQ(2U, store.FailureCount());
    EXPECT_FALSE(store.LastError().empty());
}

TEST_F(PluginRuntimeStoreTest, ReadFailureIsReportedByErrorAndMetric)
{
    PluginRuntimeStore store;
    ASSERT_TRUE(store.Open(m_databasePath));
    sqlite3* database = nullptr;
    ASSERT_EQ(SQLITE_OK, sqlite3_open(m_databasePath.c_str(), &database));
    ASSERT_EQ(SQLITE_OK, sqlite3_exec(database, "DROP TABLE plugin_runtime", nullptr, nullptr, nullptr));
    sqlite3_close(database);

    EXPECT_TRUE(store.List().empty());
    EXPECT_EQ(1U, store.FailureCount());
    EXPECT_FALSE(store.LastError().empty());
}

TEST_F(PluginRuntimeStoreTest, ConcurrentUpsertAndListAreSerialized)
{
    PluginRuntimeStore store;
    ASSERT_TRUE(store.Open(m_databasePath));
    std::atomic<bool> allSucceeded{true};
    std::vector<std::thread> threads;
    for (int threadIndex = 0; threadIndex < 4; ++threadIndex) {
        threads.emplace_back([&, threadIndex] {
            for (int itemIndex = 0; itemIndex < 30; ++itemIndex) {
                PluginMetadata metadata = MakeMetadata("shared-route");
                metadata.instanceId = "instance-" + std::to_string(threadIndex) + "-" + std::to_string(itemIndex);
                if (!store.Upsert(metadata)) {
                    allSucceeded = false;
                }
                store.List();
            }
        });
    }
    for (auto& thread : threads) {
        thread.join();
    }

    EXPECT_TRUE(allSucceeded.load());
    EXPECT_EQ(120U, store.List().size());
}

}  // namespace
}  // namespace dcp
