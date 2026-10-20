/**
 * @file PluginIdentityResolverTest.cpp
 * @brief 插件静态身份查询单元测试
 */

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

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
            "INSERT INTO plugin VALUES('dcp.acoustic_tl','内置声场','',NULL,NULL);"
            "INSERT INTO plugin VALUES('model.propogation.1','外部声场','model','propogation','1');"
            "INSERT INTO plugin_release VALUES('dcp.acoustic_tl','2.3.0',NULL,NULL);"
            "INSERT INTO plugin_release VALUES('model.propogation.1','2026.10','外部模型 Bellhop','1.5');"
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
};

TEST_F(PluginReleaseResolverTest, ResolvesExactBuiltinReleaseAndOriginalModelMetadata)
{
    const auto native = ResolvePluginRelease(m_releaseDatabasePath, "dcp.acoustic_tl", "2.3.0");
    ASSERT_EQ(native.status, IdentityResolveStatus::kFound);
    ASSERT_TRUE(native.release);
    if (!native.release) {
        return;
    }
    EXPECT_EQ(native.release->pluginId, "dcp.acoustic_tl");
    EXPECT_EQ(native.release->displayName, "内置声场");
    EXPECT_TRUE(native.release->adapter.empty());
    EXPECT_EQ(native.release->version, "2.3.0");
    const auto model = ResolvePluginRelease(m_releaseDatabasePath, "model.propogation.1", "2026.10");
    ASSERT_EQ(model.status, IdentityResolveStatus::kFound);
    ASSERT_TRUE(model.release);
    if (!model.release) {
        return;
    }
    EXPECT_EQ(model.release->pluginId, "model.propogation.1");
    EXPECT_EQ(model.release->adapter, "model");
    EXPECT_EQ(model.release->version, "2026.10");
}

TEST_F(PluginReleaseResolverTest, DoesNotGuessUnregisteredIdentityOrVersion)
{
    const auto unregistered = MakeModelPluginId("OTHER/TYPE", "001");
    ASSERT_TRUE(unregistered);
    EXPECT_EQ(
        ResolvePluginRelease(m_releaseDatabasePath, *unregistered, "2026.10").status, IdentityResolveStatus::kNotFound
    );
    EXPECT_EQ(ResolvePluginRelease(m_releaseDatabasePath, "unknown", "2.3.0").status, IdentityResolveStatus::kNotFound);
    EXPECT_EQ(
        ResolvePluginRelease(m_releaseDatabasePath, "dcp.acoustic_tl", "1.0").status, IdentityResolveStatus::kNotFound
    );
    EXPECT_EQ(
        ResolvePluginRelease(m_releaseDatabasePath, "model.other.1", "2026.10").status, IdentityResolveStatus::kNotFound
    );
    EXPECT_EQ(
        ResolvePluginRelease(m_releaseDatabasePath, "model.propogation.1", "1.0").status,
        IdentityResolveStatus::kNotFound
    );
}

TEST_F(PluginReleaseResolverTest, RegisteredReleaseDoesNotRequireContentFingerprint)
{
    WriteSql("INSERT INTO plugin_release VALUES('dcp.acoustic_tl','2.4.0',NULL,NULL);");
    const auto result = ResolvePluginRelease(m_releaseDatabasePath, "dcp.acoustic_tl", "2.4.0");
    EXPECT_EQ(result.status, IdentityResolveStatus::kFound);
    ASSERT_TRUE(result.release);
    EXPECT_EQ(result.release->version, "2.4.0");
}

TEST_F(PluginReleaseResolverTest, SameExternalMetadataAcrossTypesIsNotAnIdentityConflict)
{
    WriteSql(
        "INSERT INTO plugin VALUES('model.other.1','重复外部模型','model','other','1');"
        "INSERT INTO plugin_release VALUES('model.other.1','2026.10','外部模型 Bellhop','1.5');"
    );
    EXPECT_EQ(
        ResolvePluginRelease(m_releaseDatabasePath, "model.propogation.1", "2026.10").status,
        IdentityResolveStatus::kFound
    );
    EXPECT_EQ(
        ResolvePluginRelease(m_releaseDatabasePath, "model.other.1", "2026.10").status, IdentityResolveStatus::kFound
    );
}

TEST_F(PluginReleaseResolverTest, ResolvesModelFromTypeNameAndExternalVersionReadOnly)
{
    WriteSql(
        "INSERT INTO plugin VALUES('model.other.1','同名模型','model','other','1');"
        "INSERT INTO plugin_release VALUES('model.other.1','9.0','外部模型 Bellhop','1.5');"
    );
    const auto before = ReadBytes();
    const auto result = ResolveModelRelease(m_releaseDatabasePath, {"propogation", "外部模型 Bellhop", "1.5"});
    ASSERT_EQ(result.status, IdentityResolveStatus::kFound) << result.message;
    ASSERT_TRUE(result.release);
    EXPECT_EQ(result.release->pluginId, "model.propogation.1");
    EXPECT_EQ(result.release->version, "2026.10");
    EXPECT_EQ(result.release->functionType, "propogation");
    EXPECT_EQ(result.release->modelId, "1");
    EXPECT_EQ(before, ReadBytes());
}

TEST_F(PluginReleaseResolverTest, RejectsMissingOrAmbiguousModelMapping)
{
    for (const auto& match : std::vector<ModelReleaseMatch>{
             {"other", "外部模型 Bellhop", "1.5"},
             {"propogation", "不存在", "1.5"},
             {"propogation", "外部模型 Bellhop", "2.0"},
         }) {
        EXPECT_EQ(ResolveModelRelease(m_releaseDatabasePath, match).status, IdentityResolveStatus::kNotFound);
    }
    WriteSql(
        "INSERT INTO plugin VALUES('model.propogation.2','同名同版','model','propogation','2');"
        "INSERT INTO plugin_release VALUES('model.propogation.2','2026.10','外部模型 Bellhop','1.5');"
    );
    const auto result = ResolveModelRelease(m_releaseDatabasePath, {"propogation", "外部模型 Bellhop", "1.5"});
    EXPECT_EQ(result.status, IdentityResolveStatus::kAmbiguous);
    EXPECT_FALSE(result.release);
}

TEST_F(PluginReleaseResolverTest, RejectsMalformedModelMatchBeforeOpeningDatabase)
{
    const auto missing = m_releaseTempDir / "absent.db";
    for (const auto& match : std::vector<ModelReleaseMatch>{
             {"", "外部模型 Bellhop", "1.5"},
             {"PROPOGATION", "外部模型 Bellhop", "1.5"},
             {"other/type", "外部模型 Bellhop", "1.5"},
             {"propogation", "", "1.5"},
             {"propogation", std::string("name\0other", 10), "1.5"},
             {"propogation", "外部模型 Bellhop", "bad version"},
         }) {
        EXPECT_EQ(ResolveModelRelease(missing, match).status, IdentityResolveStatus::kInvalidArgument);
    }
    EXPECT_FALSE(fs::exists(missing));
    EXPECT_EQ(
        ResolveModelRelease(missing, {"propogation", "外部模型 Bellhop", "1.5"}).status,
        IdentityResolveStatus::kDatabaseError
    );
    EXPECT_FALSE(fs::exists(missing));
}

TEST_F(PluginReleaseResolverTest, RejectsInvalidStoredDcpVersionWhenMatchingModelMetadata)
{
    WriteSql("UPDATE plugin_release SET version='invalid' WHERE plugin_id='model.propogation.1';");
    const auto result = ResolveModelRelease(m_releaseDatabasePath, {"propogation", "外部模型 Bellhop", "1.5"});
    EXPECT_EQ(result.status, IdentityResolveStatus::kDatabaseError);
    EXPECT_FALSE(result.release);
    EXPECT_NE(result.message.find("发布版本非法"), std::string::npos);
}

TEST_F(PluginReleaseResolverTest, RejectsInvalidExternalInputBeforeOpeningDatabase)
{
    const auto missing = m_releaseTempDir / "absent.db";
    EXPECT_EQ(ResolvePluginRelease(missing, "", "1.0").status, IdentityResolveStatus::kInvalidArgument);
    EXPECT_EQ(
        ResolvePluginRelease(missing, std::string(kMaxPluginIdBytes + 1, 'p'), "1.0").status,
        IdentityResolveStatus::kInvalidArgument
    );
    EXPECT_EQ(
        ResolvePluginRelease(missing, "test.plugin", "1+" + std::string(kMaxPluginVersionBytes - 1, 'b')).status,
        IdentityResolveStatus::kInvalidArgument
    );
    EXPECT_EQ(ResolvePluginRelease(missing, "dcp.acoustic_tl", " ").status, IdentityResolveStatus::kInvalidArgument);
    const std::string embeddedNull("Bellhop\0other", 13);
    EXPECT_EQ(
        ResolvePluginRelease(m_releaseDatabasePath, embeddedNull, "1.5").status, IdentityResolveStatus::kNotFound
    );
    EXPECT_FALSE(fs::exists(missing));
}

TEST_F(PluginReleaseResolverTest, QueriesAreReadOnlyAndMissingDatabaseIsNotCreated)
{
    const auto before = ReadBytes();
    EXPECT_EQ(
        ResolvePluginRelease(m_releaseDatabasePath, "dcp.acoustic_tl", "2.3.0").status, IdentityResolveStatus::kFound
    );
    EXPECT_EQ(
        ResolvePluginRelease(m_releaseDatabasePath, "model.propogation.1", "2026.10").status,
        IdentityResolveStatus::kFound
    );
    EXPECT_EQ(
        ResolvePluginRelease(m_releaseDatabasePath, "dcp.acoustic_tl", "9.9.9").status, IdentityResolveStatus::kNotFound
    );
    EXPECT_EQ(before, ReadBytes());
    const auto missing = m_releaseTempDir / "missing.db";
    EXPECT_EQ(ResolvePluginRelease(missing, "dcp.acoustic_tl", "2.3.0").status, IdentityResolveStatus::kDatabaseError);
    EXPECT_FALSE(fs::exists(missing));
}

TEST_F(PluginReleaseResolverTest, DisplayNamesRemainOptionalAndPreserveControlBytesReadOnly)
{
    std::string maximum;
    for (std::size_t index = 0; index < 170; ++index) {
        maximum += "中";
    }
    maximum += "ab";
    ASSERT_EQ(maximum.size(), kMaxPluginDisplayNameBytes);
    const std::vector<std::pair<std::string, std::string>> cases{
        {"''", ""},
        {"' 前后空格 '", " 前后空格 "},
        {"char(0)||char(10)||char(13)||char(27)||char(127)", std::string("\0\n\r\x1b\x7f", 5)},
        {"'" + maximum + "'", maximum},
    };
    for (const auto& [expression, expected] : cases) {
        WriteSql("UPDATE plugin SET display_name=" + expression + " WHERE plugin_id='model.propogation.1';");
        const auto before = ReadBytes();
        const auto result = ResolvePluginRelease(m_releaseDatabasePath, "model.propogation.1", "2026.10");
        ASSERT_EQ(result.status, IdentityResolveStatus::kFound) << result.message;
        ASSERT_TRUE(result.release);
        if (!result.release) {
            return;
        }
        EXPECT_EQ(result.release->displayName, expected);
        EXPECT_EQ(result.release->pluginId, "model.propogation.1");
        EXPECT_EQ(result.release->adapter, "model");
        EXPECT_EQ(before, ReadBytes());
    }
}

TEST_F(PluginReleaseResolverTest, RejectsOversizedOrNontextStoredDisplayNames)
{
    for (const auto* expression :
         {"printf('%0513d',0)", "char(0)||printf('%0512d',0)", "replace(hex(zeroblob(171)),'00','中')",
          "CAST('display' AS BLOB)"}) {
        WriteSql(
            "PRAGMA ignore_check_constraints=ON;UPDATE plugin SET display_name=" + std::string(expression) +
            " WHERE plugin_id='dcp.acoustic_tl';"
        );
        const auto before = ReadBytes();
        const auto result = ResolvePluginRelease(m_releaseDatabasePath, "dcp.acoustic_tl", "2.3.0");
        EXPECT_EQ(result.status, IdentityResolveStatus::kDatabaseError);
        EXPECT_FALSE(result.release);
        EXPECT_EQ(before, ReadBytes());
    }
}

TEST_F(PluginReleaseResolverTest, UnusedExternalMappingDoesNotBlockExactRuntimeIdentity)
{
    WriteSql(
        "PRAGMA ignore_check_constraints=ON;"
        "UPDATE plugin_release SET external_name=CAST('legacy' AS BLOB),external_version=NULL "
        "WHERE plugin_id='model.propogation.1';"
        "UPDATE plugin_release SET external_name='unexpected',external_version='not-a-version' "
        "WHERE plugin_id='dcp.acoustic_tl';"
    );
    const auto before = ReadBytes();
    for (const auto& [pluginId, version] : std::vector<std::pair<std::string, std::string>>{
             {"dcp.acoustic_tl", "2.3.0"}, {"model.propogation.1", "2026.10"}
         }) {
        const auto result = ResolvePluginRelease(m_releaseDatabasePath, pluginId, version);
        ASSERT_EQ(result.status, IdentityResolveStatus::kFound) << result.message;
        ASSERT_TRUE(result.release);
        if (!result.release) {
            return;
        }
        EXPECT_EQ(result.release->pluginId, pluginId);
        EXPECT_EQ(result.release->version, version);
    }
    EXPECT_EQ(before, ReadBytes());
}

TEST_F(PluginReleaseResolverTest, ModelCombinationMustStillMatchSelectedIdentity)
{
    for (const auto* expression : {"function_type='other'", "function_type='PROPOGATION'", "model_id='01'"}) {
        WriteSql(
            "PRAGMA ignore_check_constraints=ON;UPDATE plugin SET function_type='propogation',model_id='1' "
            "WHERE plugin_id='model.propogation.1';UPDATE plugin SET " +
            std::string(expression) + " WHERE plugin_id='model.propogation.1';"
        );
        const auto before = ReadBytes();
        const auto result = ResolvePluginRelease(m_releaseDatabasePath, "model.propogation.1", "2026.10");
        EXPECT_EQ(result.status, IdentityResolveStatus::kDatabaseError);
        EXPECT_FALSE(result.release);
        EXPECT_EQ(before, ReadBytes());
    }
}

TEST_F(PluginReleaseResolverTest, DoesNotAcceptOlderSchemaOrMalformedStoredIdentity)
{
    for (const auto version : {5, 9, 11}) {
        WriteSql("PRAGMA user_version=" + std::to_string(version) + ";");
        const auto before = ReadBytes();
        EXPECT_EQ(
            ResolvePluginRelease(m_releaseDatabasePath, "dcp.acoustic_tl", "2.3.0").status,
            IdentityResolveStatus::kDatabaseError
        );
        EXPECT_EQ(before, ReadBytes());
    }
    WriteSql(
        "PRAGMA user_version=10;PRAGMA ignore_check_constraints=ON;"
        "UPDATE plugin SET function_type='other' WHERE plugin_id='dcp.acoustic_tl';"
    );
    const auto result = ResolvePluginRelease(m_releaseDatabasePath, "dcp.acoustic_tl", "2.3.0");
    EXPECT_EQ(result.status, IdentityResolveStatus::kDatabaseError);
    EXPECT_FALSE(result.release);
}

}  // namespace
}  // namespace dcp::plugin
