/**
 * @file HostExecutorTest.cpp
 * @brief HostExecutor 加载、身份解析、执行和健康检查测试
 */

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>

#include <gtest/gtest.h>
#include <sqlite3.h>

#include "plugins/Host/Executor/HostExecutor.h"
#include "plugins/Identity/PluginIdentityResolver.h"
#include "plugins/PluginConstants.h"

namespace dcp::plugin {
namespace {

namespace fs = std::filesystem;

class HostExecutorTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_tempDir = fs::temp_directory_path() / "dcp_host_executor_test";
        fs::create_directories(m_tempDir);
        m_dbPath = m_tempDir / "plugin.db";
        CreateDatabase();
    }

    void TearDown() override { fs::remove_all(m_tempDir); }

    void CreateDatabase()
    {
        sqlite3* database = nullptr;
        ASSERT_EQ(SQLITE_OK, sqlite3_open(m_dbPath.string().c_str(), &database));
        sqlite3_exec(database, "PRAGMA foreign_keys = ON;", nullptr, nullptr, nullptr);
        sqlite3_exec(database,
                     "CREATE TABLE plugin_info ("
                     "  plugin_id INTEGER PRIMARY KEY AUTOINCREMENT CHECK (plugin_id > 0),"
                     "  type TEXT NOT NULL CHECK (type IN ('model', 'host')),"
                     "  name TEXT NOT NULL CHECK (length(trim(name)) > 0),"
                     "  version TEXT NOT NULL CHECK (length(trim(version)) > 0),"
                     "  enabled INTEGER NOT NULL DEFAULT 1 CHECK (enabled IN (0, 1)),"
                     "  created_at TEXT NOT NULL DEFAULT (strftime('%Y-%m-%dT%H:%M:%fZ', 'now')),"
                     "  updated_at TEXT NOT NULL DEFAULT (strftime('%Y-%m-%dT%H:%M:%fZ', 'now')),"
                     "  UNIQUE (type, name, version)"
                     ");",
                     nullptr, nullptr, nullptr);
        sqlite3_exec(database,
                     "CREATE TABLE model_info ("
                     "  plugin_id INTEGER PRIMARY KEY,"
                     "  function_type TEXT NOT NULL CHECK (length(trim(function_type)) > 0),"
                     "  theory TEXT NOT NULL DEFAULT '',"
                     "  institution TEXT NOT NULL DEFAULT '',"
                     "  operating_system TEXT NOT NULL DEFAULT '',"
                     "  FOREIGN KEY (plugin_id) REFERENCES plugin_info(plugin_id) ON DELETE CASCADE"
                     ");",
                     nullptr, nullptr, nullptr);
        sqlite3_exec(database,
                     "INSERT INTO plugin_info(plugin_id, type, name, version, enabled) "
                     "VALUES (1001, 'host', 'demo_model', '1.0', 1);",
                     nullptr, nullptr, nullptr);
        sqlite3_exec(database, "PRAGMA user_version = 3;", nullptr, nullptr, nullptr);
        sqlite3_close(database);
    }

    fs::path m_tempDir;
    fs::path m_dbPath;
};

TEST_F(HostExecutorTest, LoadWithIdentityResolution)
{
    PluginIdentityResolver resolver(m_dbPath.string());
    std::string error;
    auto executor = HostExecutor::Load(DCP_TEST_HOST_PLUGIN_DIR, &resolver, error);
    ASSERT_NE(executor, nullptr) << error;

    const auto& descriptor = executor->Descriptor();
    EXPECT_EQ(descriptor.identity.pluginId, 1001);
    EXPECT_EQ(descriptor.identity.kind, PluginKind::kHost);
    EXPECT_EQ(descriptor.identity.name, "demo_model");
    EXPECT_EQ(descriptor.identity.packageVersion, "1.0");
    EXPECT_FALSE(descriptor.contractDigest.empty());
    EXPECT_EQ(descriptor.capabilities.size(), 1U);
    EXPECT_EQ(descriptor.capabilities.front(), "demo_model-tl");
}

TEST_F(HostExecutorTest, LoadWithoutIdentityResolution)
{
    std::string error;
    auto executor = HostExecutor::Load(DCP_TEST_HOST_PLUGIN_DIR, nullptr, error);
    ASSERT_NE(executor, nullptr) << error;

    const auto& descriptor = executor->Descriptor();
    EXPECT_EQ(descriptor.identity.pluginId, 0);
    EXPECT_EQ(descriptor.identity.name, "demo_model");
}

TEST_F(HostExecutorTest, LoadFailsForUnknownHost)
{
    sqlite3* database = nullptr;
    ASSERT_EQ(SQLITE_OK, sqlite3_open(m_dbPath.string().c_str(), &database));
    sqlite3_exec(database,
                 "DELETE FROM plugin_info WHERE name = 'demo_model';", nullptr, nullptr, nullptr);
    sqlite3_close(database);

    PluginIdentityResolver resolver(m_dbPath.string());
    std::string error;
    auto executor = HostExecutor::Load(DCP_TEST_HOST_PLUGIN_DIR, &resolver, error);
    EXPECT_EQ(executor, nullptr);
    EXPECT_FALSE(error.empty());
}

TEST_F(HostExecutorTest, LoadFailsForMissingPluginYaml)
{
    const fs::path emptyDir = m_tempDir / "empty_pkg";
    fs::create_directories(emptyDir);

    std::string error;
    auto executor = HostExecutor::Load(emptyDir, nullptr, error);
    EXPECT_EQ(executor, nullptr);
    EXPECT_NE(error.find("plugin.yaml"), std::string::npos);
}

TEST_F(HostExecutorTest, ExecuteReturnsJsonResult)
{
    std::string error;
    auto executor = HostExecutor::Load(DCP_TEST_HOST_PLUGIN_DIR, nullptr, error);
    ASSERT_NE(executor, nullptr) << error;

    const PluginExecuteResult result = executor->Execute(R"({"freq":[100]})");
    ASSERT_TRUE(result.success) << result.errorMessage;
    EXPECT_NE(result.resultJson.find("\"code\""), std::string::npos);
}

TEST_F(HostExecutorTest, ExecuteRejectsOversizedPayload)
{
    std::string error;
    auto executor = HostExecutor::Load(DCP_TEST_HOST_PLUGIN_DIR, nullptr, error);
    ASSERT_NE(executor, nullptr) << error;

    const std::string oversizedPayload(executor->MaxPayloadBytes() + 1, 'x');
    const PluginExecuteResult result = executor->Execute(oversizedPayload);
    EXPECT_FALSE(result.success);
    EXPECT_NE(result.errorMessage.find("载荷"), std::string::npos);
}

TEST_F(HostExecutorTest, HealthyReturnsTrue)
{
    std::string error;
    auto executor = HostExecutor::Load(DCP_TEST_HOST_PLUGIN_DIR, nullptr, error);
    ASSERT_NE(executor, nullptr) << error;

    std::string healthError;
    EXPECT_TRUE(executor->Healthy(healthError));
}

TEST_F(HostExecutorTest, AccessorsReturnParsedValues)
{
    std::string error;
    auto executor = HostExecutor::Load(DCP_TEST_HOST_PLUGIN_DIR, nullptr, error);
    ASSERT_NE(executor, nullptr) << error;

    EXPECT_EQ(executor->ProtocolVersion(), static_cast<int>(kPluginProtocolVersion));
    EXPECT_EQ(executor->PluginVersion(), "1.0");
    EXPECT_GT(executor->MaxConcurrency(), 0);
    EXPECT_GT(executor->MaxQueueDepth(), 0);
    EXPECT_GT(executor->MaxPayloadBytes(), 0U);
    EXPECT_GT(executor->MaxResultSizeMb(), 0);
    EXPECT_GT(executor->DefaultTimeoutMs(), 0);
}

}  // namespace
}  // namespace dcp::plugin
