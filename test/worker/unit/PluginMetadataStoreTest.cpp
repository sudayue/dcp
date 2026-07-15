/*
DCP 分布式计算平台
基于 brpc 和 protobuf 构建

本程序为自由软件，遵循 GPL-3.0 许可证
*/

#include <atomic>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>
#include <sqlite3.h>

#include "PluginManager/PluginMetadataStore.h"

namespace dcp {
namespace {

namespace fs = std::filesystem;

class PluginMetadataStoreTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_tempDirectory = fs::temp_directory_path() / "dcp_plugin_metadata_store_test";
        fs::remove_all(m_tempDirectory);
        fs::create_directories(m_tempDirectory);
        m_databasePath = (m_tempDirectory / "plugins.db").string();
    }

    void TearDown() override { fs::remove_all(m_tempDirectory); }

    PluginMetadata MakeMetadata(const std::string& pluginId) const
    {
        PluginMetadata metadata;
        metadata.pluginId = pluginId;
        metadata.port = 9001;
        metadata.pluginVersion = "1.2.3";
        metadata.catalogId = 7;
        metadata.modelInfoJson = R"({"name":"模型"})";
        metadata.algorithms = {"calculate", "quoted\"algorithm"};
        metadata.pluginType = "model";
        return metadata;
    }

    fs::path m_tempDirectory;
    std::string m_databasePath;
};

TEST_F(PluginMetadataStoreTest, InitializesSchemaAndRoundTripsJsonSafely)
{
    PluginMetadataStore store;
    ASSERT_TRUE(store.Open(m_databasePath));
    EXPECT_EQ(1, store.SchemaVersion());
    ASSERT_TRUE(store.Upsert(MakeMetadata("plugin-a")));

    const auto plugins = store.List();
    ASSERT_EQ(1U, plugins.size());
    EXPECT_EQ("plugin-a", plugins[0].pluginId);
    EXPECT_EQ((std::vector<std::string>{"calculate", "quoted\"algorithm"}), plugins[0].algorithms);
}

TEST_F(PluginMetadataStoreTest, CorruptAlgorithmsJsonDoesNotEscapeAsException)
{
    PluginMetadataStore store;
    ASSERT_TRUE(store.Open(m_databasePath));
    ASSERT_TRUE(store.Upsert(MakeMetadata("plugin-a")));

    sqlite3* database = nullptr;
    ASSERT_EQ(SQLITE_OK, sqlite3_open(m_databasePath.c_str(), &database));
    ASSERT_EQ(SQLITE_OK,
              sqlite3_exec(database, "UPDATE plugins SET algorithms = '{broken'", nullptr, nullptr, nullptr));
    sqlite3_close(database);

    std::vector<PluginMetadata> plugins;
    EXPECT_NO_THROW(plugins = store.List());
    ASSERT_EQ(1U, plugins.size());
    EXPECT_TRUE(plugins[0].algorithms.empty());
}

TEST_F(PluginMetadataStoreTest, RejectsDatabaseFromNewerSchema)
{
    sqlite3* database = nullptr;
    ASSERT_EQ(SQLITE_OK, sqlite3_open(m_databasePath.c_str(), &database));
    ASSERT_EQ(SQLITE_OK, sqlite3_exec(database, "PRAGMA user_version = 99", nullptr, nullptr, nullptr));
    sqlite3_close(database);

    PluginMetadataStore store;
    EXPECT_FALSE(store.Open(m_databasePath));
}

TEST_F(PluginMetadataStoreTest, MigratesLegacyUnversionedDatabaseWithoutDroppingRows)
{
    sqlite3* database = nullptr;
    ASSERT_EQ(SQLITE_OK, sqlite3_open(m_databasePath.c_str(), &database));
    const char* createSql =
        "CREATE TABLE plugins (plugin_id TEXT PRIMARY KEY, port INTEGER NOT NULL, "
        "plugin_version TEXT NOT NULL DEFAULT '1.0', catalog_id INTEGER NOT NULL DEFAULT -1, "
        "model_info_json TEXT NOT NULL DEFAULT '', algorithms TEXT NOT NULL DEFAULT '[]', "
        "type TEXT NOT NULL DEFAULT '', updated_at TEXT NOT NULL DEFAULT (datetime('now')));"
        "INSERT INTO plugins(plugin_id, port, algorithms) VALUES('legacy-plugin', 9001, '[\"legacy\"]');";
    ASSERT_EQ(SQLITE_OK, sqlite3_exec(database, createSql, nullptr, nullptr, nullptr));
    sqlite3_close(database);

    PluginMetadataStore store;
    ASSERT_TRUE(store.Open(m_databasePath));
    EXPECT_EQ(1, store.SchemaVersion());
    const auto plugins = store.List();
    ASSERT_EQ(1U, plugins.size());
    EXPECT_EQ("legacy-plugin", plugins[0].pluginId);
}

TEST_F(PluginMetadataStoreTest, DatabasePathThatIsDirectoryFailsCleanly)
{
    PluginMetadataStore store;
    EXPECT_FALSE(store.Open(m_tempDirectory.string()));
    EXPECT_FALSE(store.LastError().empty());
}

TEST_F(PluginMetadataStoreTest, ConcurrentUpsertAndListAreSerialized)
{
    PluginMetadataStore store;
    ASSERT_TRUE(store.Open(m_databasePath));
    std::atomic<bool> allSucceeded{true};
    std::vector<std::thread> threads;
    for (int threadIndex = 0; threadIndex < 4; ++threadIndex) {
        threads.emplace_back([&, threadIndex] {
            for (int itemIndex = 0; itemIndex < 30; ++itemIndex) {
                const std::string pluginId = "plugin-" + std::to_string(threadIndex) + "-" + std::to_string(itemIndex);
                if (!store.Upsert(MakeMetadata(pluginId))) {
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
