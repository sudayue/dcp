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
                     "CREATE TABLE plugin ("
                     "  type TEXT NOT NULL CHECK (type IN ('model', 'host')) ,"
                     "  subtype TEXT NOT NULL DEFAULT '',"
                     "  id INTEGER NOT NULL CHECK (id > 0),"
                     "  name TEXT NOT NULL CHECK (length(name) > 0 AND name = trim(name)),"
                     "  package_version TEXT NOT NULL "
                     "    CHECK (length(package_version) > 0 AND package_version = trim(package_version)),"
                     "  enabled INTEGER NOT NULL CHECK (enabled IN (0, 1)),"
                     "  PRIMARY KEY (type, subtype, id),"
                     "  UNIQUE (type, name, package_version)"
                     ");"
                     "INSERT INTO plugin(type, subtype, id, name, package_version, enabled) "
                     "VALUES ('host', '', 1001, 'demo_model', '1.0', 1);"
                     "PRAGMA user_version = 5;",
                     nullptr, nullptr, nullptr);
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

    const auto& identity = executor->Identity();
    EXPECT_EQ(identity.key, (PluginKey{PluginKind::kHost, "", 1001}));
    EXPECT_EQ(identity.name, "demo_model");
}

TEST_F(HostExecutorTest, LoadWithoutIdentityResolution)
{
    std::string error;
    auto executor = HostExecutor::Load(DCP_TEST_HOST_PLUGIN_DIR, nullptr, error);
    ASSERT_NE(executor, nullptr) << error;

    const auto& identity = executor->Identity();
    EXPECT_EQ(identity.key.id, 0);
    EXPECT_EQ(identity.name, "demo_model");
}

TEST_F(HostExecutorTest, LoadFailsForUnknownHost)
{
    sqlite3* database = nullptr;
    ASSERT_EQ(SQLITE_OK, sqlite3_open(m_dbPath.string().c_str(), &database));
    sqlite3_exec(database, "DELETE FROM plugin WHERE name = 'demo_model';", nullptr, nullptr, nullptr);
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

TEST_F(HostExecutorTest, LoadFailsForLibraryPathEscape)
{
    // plugin.yaml 的 library 含 .. 组件：必须在 dlopen 前拒绝，与 ModelExecutor 防线对齐
    const fs::path packageDir = m_tempDir / "escaped_pkg";
    fs::create_directories(packageDir);
    {
        std::ofstream file(packageDir / "plugin.yaml");
        file << "name: escaped_model\n"
             << "plugin_version: \"1.0\"\n"
             << "protocol_version: 3\n"
             << "display_name: 越界测试插件\n"
             << "library: ../libdcp_demo_model_plugin.so\n"
             << "algorithms:\n"
             << "  - escaped-tl\n";
    }

    std::string error;
    auto executor = HostExecutor::Load(packageDir, nullptr, error);
    EXPECT_EQ(executor, nullptr);
    EXPECT_FALSE(error.empty());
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
    EXPECT_EQ(32, executor->MaxResultSizeMb());
    EXPECT_GT(executor->DefaultTimeoutMs(), 0);
}

}  // namespace
}  // namespace dcp::plugin
