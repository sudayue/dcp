/**
 * @file PluginIdentityResolverTest.cpp
 * @brief PluginIdentityResolver 单元测试
 */

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>

#include <gtest/gtest.h>
#include <sqlite3.h>

#include "common/Plugin/PluginIdentity.h"
#include "plugins/Identity/PluginIdentityResolver.h"

namespace dcp::plugin {
namespace {

namespace fs = std::filesystem;

class PluginIdentityResolverTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_tempDir = fs::temp_directory_path() / "dcp_resolver_test";
        fs::create_directories(m_tempDir);
        m_dbPath = m_tempDir / "plugin.db";
        CreateDatabase();
    }

    void TearDown() override { fs::remove_all(m_tempDir); }

    void CreateDatabase()
    {
        sqlite3* database = nullptr;
        ASSERT_EQ(SQLITE_OK, sqlite3_open(m_dbPath.string().c_str(), &database));
        const char* schema =
            "CREATE TABLE plugin("
            "type TEXT,subtype TEXT NOT NULL DEFAULT '',id INTEGER,name TEXT,"
            "package_version TEXT,enabled INTEGER,PRIMARY KEY(type,subtype,id));"
            "PRAGMA user_version=5;";
        ASSERT_EQ(SQLITE_OK, sqlite3_exec(database, schema, nullptr, nullptr, nullptr));
        sqlite3_exec(database,
                     "INSERT INTO plugin VALUES('model','',7,'test_model','1.5',1);"
                     "INSERT INTO plugin VALUES('model','',10,'test_model','2.0',1);"
                     "INSERT INTO plugin VALUES('host','',8,'test_host','2.0',1);"
                     "INSERT INTO plugin VALUES('model','',9,'disabled_model','1.0',0);",
                     nullptr, nullptr, nullptr);
        sqlite3_close(database);
    }

    fs::path m_tempDir;
    fs::path m_dbPath;
};

TEST_F(PluginIdentityResolverTest, ResolvesKnownModelPluginId)
{
    PluginIdentityResolver resolver(m_dbPath);
    const auto result = resolver.Resolve(PluginKind::kModel, "test_model", "1.5");

    ASSERT_EQ(result.status, IdentityResolveStatus::kFound);
    ASSERT_TRUE(result.identity.has_value());
    EXPECT_EQ(result.identity->key, (PluginKey{PluginType::kModel, "", 7}));
    EXPECT_EQ(result.identity->name, "test_model");
}

TEST_F(PluginIdentityResolverTest, ResolvesKnownHostIdentity)
{
    PluginIdentityResolver resolver(m_dbPath);
    const auto result = resolver.Resolve(PluginKind::kHost, "test_host", "2.0");

    ASSERT_EQ(result.status, IdentityResolveStatus::kFound);
    ASSERT_TRUE(result.identity.has_value());
    EXPECT_EQ(result.identity->key, (PluginKey{PluginType::kHost, "", 8}));
}

TEST_F(PluginIdentityResolverTest, ReturnsNotFoundForUnknownName)
{
    PluginIdentityResolver resolver(m_dbPath);
    const auto result = resolver.Resolve(PluginKind::kModel, "unknown_model", "1.0");

    EXPECT_EQ(result.status, IdentityResolveStatus::kNotFound);
    EXPECT_FALSE(result.identity.has_value());
    EXPECT_FALSE(result.message.empty());
}

TEST_F(PluginIdentityResolverTest, ReturnsNotFoundForWrongVersion)
{
    PluginIdentityResolver resolver(m_dbPath);
    const auto result = resolver.Resolve(PluginKind::kModel, "test_model", "9.9");

    EXPECT_EQ(result.status, IdentityResolveStatus::kNotFound);
}

TEST_F(PluginIdentityResolverTest, ReturnsDisabledForDisabledPlugin)
{
    PluginIdentityResolver resolver(m_dbPath);
    const auto result = resolver.Resolve(PluginKind::kModel, "disabled_model", "1.0");

    EXPECT_EQ(result.status, IdentityResolveStatus::kDisabled);
    EXPECT_FALSE(result.identity.has_value());
}

TEST_F(PluginIdentityResolverTest, ReturnsDatabaseErrorForMissingDatabase)
{
    PluginIdentityResolver resolver(m_tempDir / "nonexistent.db");
    const auto result = resolver.Resolve(PluginKind::kModel, "test_model", "1.5");

    EXPECT_EQ(result.status, IdentityResolveStatus::kDatabaseError);
}

TEST_F(PluginIdentityResolverTest, ReturnsNotFoundForWrongKind)
{
    PluginIdentityResolver resolver(m_dbPath);
    const auto result = resolver.Resolve(PluginKind::kHost, "test_model", "1.5");

    EXPECT_EQ(result.status, IdentityResolveStatus::kNotFound);
}

TEST_F(PluginIdentityResolverTest, RejectsSchemaV4Database)
{
    sqlite3* database = nullptr;
    ASSERT_EQ(SQLITE_OK, sqlite3_open(m_dbPath.string().c_str(), &database));
    ASSERT_EQ(SQLITE_OK, sqlite3_exec(database, "PRAGMA user_version=4;", nullptr, nullptr, nullptr));
    sqlite3_close(database);

    PluginIdentityResolver resolver(m_dbPath);
    const auto result = resolver.Resolve(PluginKind::kModel, "test_model", "1.5");

    EXPECT_EQ(IdentityResolveStatus::kDatabaseError, result.status);
    EXPECT_NE(std::string::npos, result.message.find("期望 5"));
}

TEST_F(PluginIdentityResolverTest, PreservesPluginIdBeyondInt32Range)
{
    sqlite3* database = nullptr;
    ASSERT_EQ(SQLITE_OK, sqlite3_open(m_dbPath.string().c_str(), &database));
    sqlite3_exec(database, "INSERT INTO plugin VALUES('model','',2147483648,'big_model','1.0',1);", nullptr, nullptr,
                 nullptr);
    sqlite3_close(database);

    PluginIdentityResolver resolver(m_dbPath);
    const auto result = resolver.Resolve(PluginKind::kModel, "big_model", "1.0");

    ASSERT_EQ(result.status, IdentityResolveStatus::kFound);
    EXPECT_EQ(result.identity->key.id, INT64_C(2147483648));
}

TEST_F(PluginIdentityResolverTest, RejectsInvalidSubtypeReturnedByDatabase)
{
    sqlite3* database = nullptr;
    ASSERT_EQ(SQLITE_OK, sqlite3_open(m_dbPath.string().c_str(), &database));
    sqlite3_exec(database, "INSERT INTO plugin VALUES('model','Invalid',11,'bad_model','1.0',1);", nullptr, nullptr,
                 nullptr);
    sqlite3_close(database);

    PluginIdentityResolver resolver(m_dbPath);
    const auto result = resolver.Resolve(PluginKind::kModel, "bad_model", "1.0");

    EXPECT_EQ(IdentityResolveStatus::kDatabaseError, result.status);
    EXPECT_NE(std::string::npos, result.message.find("subtype"));
}

TEST_F(PluginIdentityResolverTest, AcceptsCompositeIdentityAndBuildsThreePartRouteKey)
{
    sqlite3* database = nullptr;
    ASSERT_EQ(SQLITE_OK, sqlite3_open(m_dbPath.string().c_str(), &database));
    sqlite3_exec(database, "INSERT INTO plugin VALUES('model','route',12,'route_model','1.0',1);", nullptr, nullptr,
                 nullptr);
    sqlite3_close(database);

    PluginIdentityResolver resolver(m_dbPath);
    const auto result = resolver.Resolve(PluginKind::kModel, "route_model", "1.0");

    ASSERT_EQ(IdentityResolveStatus::kFound, result.status);
    ASSERT_TRUE(result.identity.has_value());
    EXPECT_EQ(result.identity->key, (PluginKey{PluginType::kModel, "route", 12}));
    EXPECT_EQ(MakeRouteKey(result.identity->key), "model/route/12");
}

TEST_F(PluginIdentityResolverTest, AcceptsSharedIdAcrossSubtypes)
{
    sqlite3* database = nullptr;
    ASSERT_EQ(SQLITE_OK, sqlite3_open(m_dbPath.string().c_str(), &database));
    sqlite3_exec(database, "INSERT INTO plugin VALUES('model','route',7,'route_model','1.0',1);", nullptr, nullptr,
                 nullptr);
    sqlite3_close(database);

    PluginIdentityResolver resolver(m_dbPath);
    const auto compositeResult = resolver.Resolve(PluginKind::kModel, "route_model", "1.0");
    ASSERT_EQ(IdentityResolveStatus::kFound, compositeResult.status);
    EXPECT_EQ(compositeResult.identity->key, (PluginKey{PluginType::kModel, "route", 7}));
    EXPECT_EQ(MakeRouteKey(compositeResult.identity->key), "model/route/7");

    const auto plainResult = resolver.Resolve(PluginKind::kModel, "test_model", "1.5");
    ASSERT_EQ(IdentityResolveStatus::kFound, plainResult.status);
    EXPECT_EQ(plainResult.identity->key, (PluginKey{PluginType::kModel, "", 7}));
    EXPECT_EQ(MakeRouteKey(plainResult.identity->key), "model/7");
}

TEST_F(PluginIdentityResolverTest, AcceptsSharedIdAcrossTypes)
{
    sqlite3* database = nullptr;
    ASSERT_EQ(SQLITE_OK, sqlite3_open(m_dbPath.string().c_str(), &database));
    sqlite3_exec(database, "INSERT INTO plugin VALUES('host','',7,'duplicate_id_host','1.0',1);", nullptr, nullptr,
                 nullptr);
    sqlite3_close(database);

    PluginIdentityResolver resolver(m_dbPath);
    const auto hostResult = resolver.Resolve(PluginKind::kHost, "duplicate_id_host", "1.0");
    ASSERT_EQ(IdentityResolveStatus::kFound, hostResult.status);
    EXPECT_EQ(hostResult.identity->key, (PluginKey{PluginType::kHost, "", 7}));
    EXPECT_EQ(MakeRouteKey(hostResult.identity->key), "host/7");

    const auto modelResult = resolver.Resolve(PluginKind::kModel, "test_model", "1.5");
    ASSERT_EQ(IdentityResolveStatus::kFound, modelResult.status);
    EXPECT_EQ(modelResult.identity->key, (PluginKey{PluginType::kModel, "", 7}));
}

TEST_F(PluginIdentityResolverTest, ListsRegisteredVersionsForDiagnostics)
{
    PluginIdentityResolver resolver(m_dbPath);
    const auto result = resolver.ListVersions(PluginKind::kModel, "test_model");

    ASSERT_EQ(IdentityResolveStatus::kFound, result.status);
    ASSERT_EQ(2U, result.versions.size());
    EXPECT_EQ("1.5", result.versions[0]);
    EXPECT_EQ("2.0", result.versions[1]);
}

TEST_F(PluginIdentityResolverTest, ListVersionsReturnsNotFoundForUnknownName)
{
    PluginIdentityResolver resolver(m_dbPath);
    const auto result = resolver.ListVersions(PluginKind::kModel, "missing");

    EXPECT_EQ(IdentityResolveStatus::kNotFound, result.status);
    EXPECT_TRUE(result.versions.empty());
}

}  // namespace
}  // namespace dcp::plugin
