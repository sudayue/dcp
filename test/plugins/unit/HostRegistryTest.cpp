#include <filesystem>
#include <string>

#include <gtest/gtest.h>
#include <sqlite3.h>

#include "plugins/Host/Registry/HostRegistry.h"

namespace dcp {
namespace {

class HostRegistryTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_databasePath = std::filesystem::temp_directory_path() / "dcp_host_registry_test.db";
        std::filesystem::remove(m_databasePath);
    }

    void TearDown() override { std::filesystem::remove(m_databasePath); }

    void CreateDatabase(const std::string& dataSql, int schemaVersion = 3)
    {
        sqlite3* database = nullptr;
        ASSERT_EQ(SQLITE_OK, sqlite3_open(m_databasePath.c_str(), &database));
        const std::string sql =
            "CREATE TABLE plugin_info (plugin_id INTEGER PRIMARY KEY, type TEXT NOT NULL, name TEXT NOT NULL, "
            "version TEXT NOT NULL, enabled INTEGER NOT NULL); PRAGMA user_version=" +
            std::to_string(schemaVersion) + ";" + dataSql;
        char* error = nullptr;
        ASSERT_EQ(SQLITE_OK, sqlite3_exec(database, sql.c_str(), nullptr, nullptr, &error)) << (error ? error : "");
        sqlite3_free(error);
        sqlite3_close(database);
    }

    std::filesystem::path m_databasePath;
};

TEST_F(HostRegistryTest, ResolvesEnabledHostIdentity)
{
    CreateDatabase("INSERT INTO plugin_info VALUES (1001, 'host', 'demo_model', '1.0', 1);");
    const HostResolutionResult result = HostRegistry(m_databasePath.string()).Resolve("demo_model", "1.0");
    ASSERT_TRUE(result.IsResolved());
    ASSERT_TRUE(result.identity.has_value());
    EXPECT_EQ(1001, result.identity->pluginId);
    EXPECT_EQ("host", result.identity->pluginType);
    EXPECT_EQ("demo_model", result.identity->name);
    EXPECT_EQ("1.0", result.identity->version);
    EXPECT_EQ("host/1001", result.identity->routeKey);
}

TEST_F(HostRegistryTest, RejectsUnknownDisabledAndWrongTypeIdentity)
{
    CreateDatabase(
        "INSERT INTO plugin_info VALUES (1001, 'host', 'disabled', '1.0', 0);"
        "INSERT INTO plugin_info VALUES (7, 'model', 'model_only', '1.0', 1);");
    EXPECT_EQ(HostResolutionStatus::kDisabled, HostRegistry(m_databasePath.string()).Resolve("disabled", "1.0").status);
    EXPECT_EQ(HostResolutionStatus::kNotRegistered,
              HostRegistry(m_databasePath.string()).Resolve("model_only", "1.0").status);
    EXPECT_EQ(HostResolutionStatus::kNotRegistered,
              HostRegistry(m_databasePath.string()).Resolve("missing", "1.0").status);
}

TEST_F(HostRegistryTest, RejectsIncompatibleSchema)
{
    CreateDatabase("", 2);
    EXPECT_EQ(HostResolutionStatus::kSchemaIncompatible,
              HostRegistry(m_databasePath.string()).Resolve("demo_model", "1.0").status);
}

}  // namespace
}  // namespace dcp
