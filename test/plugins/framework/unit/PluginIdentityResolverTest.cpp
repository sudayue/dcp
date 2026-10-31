/**
 * @file PluginIdentityResolverTest.cpp
 * @brief 插件静态身份的只读查询、唯一匹配与目录边界。
 */

#include <cstddef>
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

class PluginIdentityResolverTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_directory = fs::temp_directory_path() / ("dcp_identity_resolver_" + GenerateUuidV4());
        fs::create_directories(m_directory);
        m_databasePath = m_directory / "plugin.db";
        std::ifstream input(DCP_PLUGIN_SCHEMA_PATH);
        ASSERT_TRUE(input.good());
        const std::string schema((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
        WriteSql(schema);
        WriteSql(
            "INSERT INTO plugin VALUES('dcp.acoustic_tl','内置声场','',NULL,NULL,NULL);"
            "INSERT INTO plugin VALUES('model.propogation.1','外部声场','model','propogation','1','外部模型 Bellhop');"
        );
    }

    void TearDown() override { fs::remove_all(m_directory); }

    void WriteSql(const std::string& sql)
    {
        sqlite3* rawDatabase = nullptr;
        const int opened = sqlite3_open(m_databasePath.string().c_str(), &rawDatabase);
        const std::unique_ptr<sqlite3, decltype(&sqlite3_close)> database(rawDatabase, sqlite3_close);
        ASSERT_EQ(opened, SQLITE_OK);
        ASSERT_EQ(sqlite3_exec(database.get(), sql.c_str(), nullptr, nullptr, nullptr), SQLITE_OK)
            << sqlite3_errmsg(database.get());
    }

    std::string ReadBytes() const
    {
        std::ifstream input(m_databasePath, std::ios::binary);
        return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
    }

    fs::path m_directory;
    fs::path m_databasePath;
};

TEST_F(PluginIdentityResolverTest, ResolvesBuiltinAndModelWithoutStaticReleaseRecord)
{
    const auto native = ResolvePluginIdentity(m_databasePath, "dcp.acoustic_tl");
    ASSERT_EQ(native.status, IdentityResolveStatus::kFound);
    if (!native.identity) {
        FAIL() << "已找到的内置插件未返回身份";
    }
    EXPECT_EQ(native.identity->pluginId, "dcp.acoustic_tl");
    EXPECT_EQ(native.identity->displayName, "内置声场");
    EXPECT_TRUE(native.identity->adapter.empty());
    EXPECT_TRUE(native.identity->functionType.empty());
    EXPECT_TRUE(native.identity->modelId.empty());

    const auto model = ResolvePluginIdentity(m_databasePath, "model.propogation.1");
    ASSERT_EQ(model.status, IdentityResolveStatus::kFound);
    if (!model.identity) {
        FAIL() << "已找到的 Model 插件未返回身份";
    }
    EXPECT_EQ(model.identity->pluginId, "model.propogation.1");
    EXPECT_EQ(model.identity->adapter, "model");
    EXPECT_EQ(model.identity->functionType, "propogation");
    EXPECT_EQ(model.identity->modelId, "1");
}

TEST_F(PluginIdentityResolverTest, DoesNotGuessUnregisteredIdentity)
{
    for (const auto* pluginId : {"unknown", "model.other.1", "model.propogation.2"}) {
        const auto result = ResolvePluginIdentity(m_databasePath, pluginId);
        EXPECT_EQ(result.status, IdentityResolveStatus::kNotFound);
        EXPECT_FALSE(result.identity);
    }
}

TEST_F(PluginIdentityResolverTest, ResolvesModelFromStableTypeAndNameReadOnly)
{
    WriteSql("INSERT INTO plugin VALUES('model.other.1','同名模型','model','other','1','外部模型 Bellhop');");
    const auto before = ReadBytes();
    const auto result = ResolveModelIdentity(m_databasePath, {"propogation", "外部模型 Bellhop"});
    ASSERT_EQ(result.status, IdentityResolveStatus::kFound) << result.message;
    if (!result.identity) {
        FAIL() << "身份查询成功但未返回身份";
    }
    EXPECT_EQ(result.identity->pluginId, "model.propogation.1");
    EXPECT_EQ(result.identity->functionType, "propogation");
    EXPECT_EQ(result.identity->modelId, "1");
    EXPECT_EQ(before, ReadBytes());
}

TEST_F(PluginIdentityResolverTest, RejectsMissingAndAmbiguousModelIdentity)
{
    for (const auto& match :
         std::vector<ModelIdentityMatch>{{"other", "外部模型 Bellhop"}, {"propogation", "不存在"}}) {
        const auto result = ResolveModelIdentity(m_databasePath, match);
        EXPECT_EQ(result.status, IdentityResolveStatus::kNotFound);
        EXPECT_FALSE(result.identity);
    }
    WriteSql("INSERT INTO plugin VALUES('model.propogation.2','同名模型','model','propogation','2','外部模型 Bellhop');"
    );
    const auto result = ResolveModelIdentity(m_databasePath, {"propogation", "外部模型 Bellhop"});
    EXPECT_EQ(result.status, IdentityResolveStatus::kAmbiguous);
    EXPECT_FALSE(result.identity);
}

TEST_F(PluginIdentityResolverTest, RejectsMalformedModelMatchBeforeOpeningDatabase)
{
    const auto missing = m_directory / "absent.db";
    for (const auto& match : std::vector<ModelIdentityMatch>{
             {"", "外部模型 Bellhop"},
             {"PROPOGATION", "外部模型 Bellhop"},
             {"other/type", "外部模型 Bellhop"},
             {"propogation", ""},
             {"propogation", std::string("name\0other", 10)},
             {"propogation", std::string(kMaxPluginDisplayNameBytes + 1, 'x')},
         }) {
        EXPECT_EQ(ResolveModelIdentity(missing, match).status, IdentityResolveStatus::kInvalidArgument);
    }
    EXPECT_FALSE(fs::exists(missing));
}

TEST_F(PluginIdentityResolverTest, RejectsInvalidPluginInputBeforeOpeningDatabase)
{
    const auto missing = m_directory / "absent.db";
    EXPECT_EQ(ResolvePluginIdentity(missing, "").status, IdentityResolveStatus::kInvalidArgument);
    EXPECT_EQ(
        ResolvePluginIdentity(missing, std::string(kMaxPluginIdBytes + 1, 'p')).status,
        IdentityResolveStatus::kInvalidArgument
    );
    const std::string embeddedNull("Bellhop\0other", 13);
    EXPECT_EQ(ResolvePluginIdentity(m_databasePath, embeddedNull).status, IdentityResolveStatus::kNotFound);
    EXPECT_FALSE(fs::exists(missing));
}

TEST_F(PluginIdentityResolverTest, QueriesDoNotWriteOrCreateDatabase)
{
    const auto before = ReadBytes();
    EXPECT_EQ(ResolvePluginIdentity(m_databasePath, "dcp.acoustic_tl").status, IdentityResolveStatus::kFound);
    EXPECT_EQ(
        ResolveModelIdentity(m_databasePath, {"propogation", "外部模型 Bellhop"}).status, IdentityResolveStatus::kFound
    );
    EXPECT_EQ(ResolvePluginIdentity(m_databasePath, "missing").status, IdentityResolveStatus::kNotFound);
    EXPECT_EQ(before, ReadBytes());
    const auto missing = m_directory / "missing.db";
    EXPECT_EQ(ResolvePluginIdentity(missing, "dcp.acoustic_tl").status, IdentityResolveStatus::kDatabaseError);
    EXPECT_EQ(
        ResolveModelIdentity(missing, {"propogation", "外部模型 Bellhop"}).status, IdentityResolveStatus::kDatabaseError
    );
    EXPECT_FALSE(fs::exists(missing));
}

TEST_F(PluginIdentityResolverTest, DisplayNamesRemainOptionalAndPreserveControlBytesReadOnly)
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
        const auto result = ResolvePluginIdentity(m_databasePath, "model.propogation.1");
        ASSERT_EQ(result.status, IdentityResolveStatus::kFound) << result.message;
        if (!result.identity) {
            FAIL() << "身份查询成功但未返回身份";
        }
        EXPECT_EQ(result.identity->displayName, expected);
        EXPECT_EQ(result.identity->pluginId, "model.propogation.1");
        EXPECT_EQ(before, ReadBytes());
    }
}

TEST_F(PluginIdentityResolverTest, RejectsOversizedOrNontextStoredDisplayNames)
{
    for (const auto* expression :
         {"printf('%0513d',0)", "char(0)||printf('%0512d',0)", "replace(hex(zeroblob(171)),'00','中')",
          "CAST('display' AS BLOB)"}) {
        WriteSql(
            "PRAGMA ignore_check_constraints=ON;UPDATE plugin SET display_name=" + std::string(expression) +
            " WHERE plugin_id='dcp.acoustic_tl';"
        );
        const auto before = ReadBytes();
        const auto result = ResolvePluginIdentity(m_databasePath, "dcp.acoustic_tl");
        EXPECT_EQ(result.status, IdentityResolveStatus::kDatabaseError);
        EXPECT_FALSE(result.identity);
        EXPECT_EQ(before, ReadBytes());
    }
}

TEST_F(PluginIdentityResolverTest, ExactIdentityQueryDoesNotConsumeExternalName)
{
    WriteSql(
        "PRAGMA ignore_check_constraints=ON;"
        "UPDATE plugin SET external_name=CAST('legacy' AS BLOB) WHERE plugin_id='model.propogation.1';"
        "UPDATE plugin SET external_name='unexpected' WHERE plugin_id='dcp.acoustic_tl';"
    );
    const auto before = ReadBytes();
    for (const auto* pluginId : {"dcp.acoustic_tl", "model.propogation.1"}) {
        const auto result = ResolvePluginIdentity(m_databasePath, pluginId);
        ASSERT_EQ(result.status, IdentityResolveStatus::kFound) << result.message;
        if (!result.identity) {
            FAIL() << "身份查询成功但未返回身份";
        }
        EXPECT_EQ(result.identity->pluginId, pluginId);
    }
    EXPECT_EQ(before, ReadBytes());
}

TEST_F(PluginIdentityResolverTest, ModelCombinationMustMatchStoredIdentity)
{
    for (const auto* expression : {"function_type='other'", "function_type='PROPOGATION'", "model_id='01'"}) {
        WriteSql(
            "PRAGMA ignore_check_constraints=ON;UPDATE plugin SET function_type='propogation',model_id='1' "
            "WHERE plugin_id='model.propogation.1';UPDATE plugin SET " +
            std::string(expression) + " WHERE plugin_id='model.propogation.1';"
        );
        const auto before = ReadBytes();
        const auto result = ResolvePluginIdentity(m_databasePath, "model.propogation.1");
        EXPECT_EQ(result.status, IdentityResolveStatus::kDatabaseError);
        EXPECT_FALSE(result.identity);
        EXPECT_EQ(before, ReadBytes());
    }
}

TEST_F(PluginIdentityResolverTest, RejectsOlderSchemaAndMalformedStoredIdentity)
{
    for (const auto version : {5, 9, 10, 11, 13}) {
        WriteSql("PRAGMA user_version=" + std::to_string(version) + ";");
        const auto before = ReadBytes();
        EXPECT_EQ(
            ResolvePluginIdentity(m_databasePath, "dcp.acoustic_tl").status, IdentityResolveStatus::kDatabaseError
        );
        EXPECT_EQ(
            ResolveModelIdentity(m_databasePath, {"propogation", "外部模型 Bellhop"}).status,
            IdentityResolveStatus::kDatabaseError
        );
        EXPECT_EQ(before, ReadBytes());
    }
    WriteSql(
        "PRAGMA user_version=12;PRAGMA ignore_check_constraints=ON;"
        "UPDATE plugin SET function_type='other' WHERE plugin_id='dcp.acoustic_tl';"
    );
    const auto result = ResolvePluginIdentity(m_databasePath, "dcp.acoustic_tl");
    EXPECT_EQ(result.status, IdentityResolveStatus::kDatabaseError);
    EXPECT_FALSE(result.identity);
}

}  // namespace
}  // namespace dcp::plugin
