/**
 * @file PluginIdentityResolverTest.cpp
 * @brief PluginIdentityResolver 单元测试
 */

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>

#include <gtest/gtest.h>
#include <sqlite3.h>

#include "infra/identity/Uuid.h"
#include "plugins/framework/application/PluginIdentityResolver.h"

namespace dcp::plugin {
namespace {

namespace fs = std::filesystem;

class PluginReleaseResolverTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_releaseTempDir = fs::temp_directory_path() / ("dcp_release_resolver_" + GenerateUuidV4());
        fs::create_directories(m_releaseTempDir);
        m_releaseDatabasePath = m_releaseTempDir / "plugin.db";
        std::ifstream input(DCP_PLUGIN_SCHEMA_PATH);
        ASSERT_TRUE(input.good());
        const std::string schema((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
        WriteSql(schema);
        WriteSql(
            "INSERT INTO plugin VALUES('dcp.acoustic_tl','内置声场','builtin','',1);"
            "INSERT INTO plugin VALUES('model.bellhop','外部声场','external','model',1);"
            "INSERT INTO plugin_release VALUES('dcp.acoustic_tl','2.3.0','" +
            m_digest +
            "',NULL,NULL,1);"
            "INSERT INTO plugin_release VALUES('model.bellhop','2026.10','" +
            m_digest + "','外部模型 Bellhop','1.5',1);"
        );
    }

    void TearDown() override { fs::remove_all(m_releaseTempDir); }

    void WriteSql(const std::string& sql)
    {
        sqlite3* rawDatabase = nullptr;
        const int opened = sqlite3_open(m_releaseDatabasePath.string().c_str(), &rawDatabase);
        const std::unique_ptr<sqlite3, decltype(&sqlite3_close)> database(rawDatabase, sqlite3_close);
        ASSERT_EQ(opened, SQLITE_OK);
        ASSERT_EQ(sqlite3_exec(database.get(), sql.c_str(), nullptr, nullptr, nullptr), SQLITE_OK)
            << sqlite3_errmsg(database.get());
    }

    std::string ReadBytes() const
    {
        std::ifstream input(m_releaseDatabasePath, std::ios::binary);
        return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
    }

    fs::path m_releaseTempDir;
    fs::path m_releaseDatabasePath;
    const std::string m_digest = std::string(64, 'a');
};

TEST_F(PluginReleaseResolverTest, ResolvesExactBuiltinReleaseAndOriginalModelMetadata)
{
    PluginIdentityResolver resolver(m_releaseDatabasePath);
    const auto native = resolver.Resolve("dcp.acoustic_tl", "2.3.0", m_digest);
    ASSERT_EQ(native.status, IdentityResolveStatus::kFound);
    ASSERT_TRUE(native.release);
    if (!native.release) {
        return;
    }
    EXPECT_EQ(native.release->pluginId, "dcp.acoustic_tl");
    EXPECT_EQ(native.release->displayName, "内置声场");
    EXPECT_EQ(native.release->source, PluginSource::kBuiltin);
    EXPECT_TRUE(native.release->adapter.empty());
    EXPECT_EQ(native.release->version, "2.3.0");
    EXPECT_EQ(native.release->packageDigest, m_digest);
    const auto model = resolver.ResolveModel("外部模型 Bellhop", "1.5", m_digest);
    ASSERT_EQ(model.status, IdentityResolveStatus::kFound);
    ASSERT_TRUE(model.release);
    if (!model.release) {
        return;
    }
    EXPECT_EQ(model.release->pluginId, "model.bellhop");
    EXPECT_EQ(model.release->source, PluginSource::kExternal);
    EXPECT_EQ(model.release->adapter, "model");
    EXPECT_EQ(model.release->version, "2026.10");
}

TEST_F(PluginReleaseResolverTest, DoesNotGuessUnregisteredIdentityOrVersion)
{
    PluginIdentityResolver resolver(m_releaseDatabasePath);
    EXPECT_EQ(resolver.Resolve("unknown", "2.3.0", m_digest).status, IdentityResolveStatus::kNotFound);
    EXPECT_EQ(resolver.Resolve("dcp.acoustic_tl", "1.0", m_digest).status, IdentityResolveStatus::kNotFound);
    EXPECT_EQ(resolver.ResolveModel("Bellhop", "1.5", m_digest).status, IdentityResolveStatus::kNotFound);
    EXPECT_EQ(resolver.ResolveModel("外部模型 Bellhop", "1.0", m_digest).status, IdentityResolveStatus::kNotFound);
}

TEST_F(PluginReleaseResolverTest, DistinguishesDisabledUnboundAndMismatchedDigest)
{
    PluginIdentityResolver resolver(m_releaseDatabasePath);
    const auto wrong = resolver.Resolve("dcp.acoustic_tl", "2.3.0", std::string(64, 'b'));
    EXPECT_EQ(wrong.status, IdentityResolveStatus::kDigestMismatch);
    EXPECT_FALSE(wrong.release);
    WriteSql("UPDATE plugin SET enabled=0 WHERE plugin_id='dcp.acoustic_tl';");
    EXPECT_EQ(resolver.Resolve("dcp.acoustic_tl", "2.3.0", m_digest).status, IdentityResolveStatus::kDisabled);
    WriteSql("UPDATE plugin_release SET enabled=0 WHERE plugin_id='model.bellhop';");
    EXPECT_EQ(resolver.ResolveModel("外部模型 Bellhop", "1.5", m_digest).status, IdentityResolveStatus::kDisabled);
    WriteSql(
        "INSERT INTO plugin_release VALUES('dcp.acoustic_tl','2.4.0',NULL,NULL,NULL,1);"
        "UPDATE plugin SET enabled=1 WHERE plugin_id='dcp.acoustic_tl';"
    );
    const auto unbound = resolver.Resolve("dcp.acoustic_tl", "2.4.0", m_digest);
    EXPECT_EQ(unbound.status, IdentityResolveStatus::kDigestUnbound);
    EXPECT_FALSE(unbound.release);
}

TEST_F(PluginReleaseResolverTest, AmbiguousExternalMappingFailsClosed)
{
    WriteSql(
        "INSERT INTO plugin VALUES('model.other','重复外部模型','external','model',1);"
        "INSERT INTO plugin_release VALUES('model.other','1.0','" +
        m_digest + "','外部模型 Bellhop','1.5',1);"
    );
    PluginIdentityResolver resolver(m_releaseDatabasePath);
    const auto result = resolver.ResolveModel("外部模型 Bellhop", "1.5", m_digest);
    EXPECT_EQ(result.status, IdentityResolveStatus::kDatabaseError);
    EXPECT_FALSE(result.release);
}

TEST_F(PluginReleaseResolverTest, RejectsInvalidExternalInputBeforeOpeningDatabase)
{
    PluginIdentityResolver resolver(m_releaseTempDir / "absent.db");
    EXPECT_EQ(resolver.Resolve("model/acoustic/12", "1.0", m_digest).status, IdentityResolveStatus::kInvalidArgument);
    EXPECT_EQ(resolver.Resolve("dcp.acoustic_tl", " ", m_digest).status, IdentityResolveStatus::kInvalidArgument);
    EXPECT_EQ(resolver.Resolve("dcp.acoustic_tl", "1.0", "fake").status, IdentityResolveStatus::kInvalidArgument);
    const std::string embeddedNull("Bellhop\0other", 13);
    EXPECT_EQ(resolver.ResolveModel(embeddedNull, "1.5", m_digest).status, IdentityResolveStatus::kInvalidArgument);
    EXPECT_FALSE(fs::exists(m_releaseTempDir / "absent.db"));
}

TEST_F(PluginReleaseResolverTest, QueriesAreReadOnlyAndMissingDatabaseIsNotCreated)
{
    PluginIdentityResolver resolver(m_releaseDatabasePath);
    const auto before = ReadBytes();
    EXPECT_EQ(resolver.Resolve("dcp.acoustic_tl", "2.3.0", m_digest).status, IdentityResolveStatus::kFound);
    EXPECT_EQ(resolver.ResolveModel("外部模型 Bellhop", "1.5", m_digest).status, IdentityResolveStatus::kFound);
    EXPECT_EQ(resolver.Resolve("dcp.acoustic_tl", "unknown", m_digest).status, IdentityResolveStatus::kNotFound);
    EXPECT_EQ(before, ReadBytes());
    const auto missing = m_releaseTempDir / "missing.db";
    EXPECT_EQ(
        PluginIdentityResolver(missing).Resolve("dcp.acoustic_tl", "2.3.0", m_digest).status,
        IdentityResolveStatus::kDatabaseError
    );
    EXPECT_FALSE(fs::exists(missing));
}

TEST_F(PluginReleaseResolverTest, DoesNotAcceptOlderSchemaOrMalformedStoredIdentity)
{
    PluginIdentityResolver resolver(m_releaseDatabasePath);
    WriteSql("PRAGMA user_version=5;");
    EXPECT_EQ(resolver.Resolve("dcp.acoustic_tl", "2.3.0", m_digest).status, IdentityResolveStatus::kDatabaseError);
    WriteSql(
        "PRAGMA user_version=6;PRAGMA ignore_check_constraints=ON;"
        "UPDATE plugin SET source='unknown' WHERE plugin_id='dcp.acoustic_tl';"
    );
    const auto result = resolver.Resolve("dcp.acoustic_tl", "2.3.0", m_digest);
    EXPECT_EQ(result.status, IdentityResolveStatus::kDatabaseError);
    EXPECT_FALSE(result.release);
}

}  // namespace
}  // namespace dcp::plugin
