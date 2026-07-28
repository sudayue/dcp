#include <atomic>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include <gtest/gtest.h>
#include <sqlite3.h>
#include <unistd.h>

#include "plugins/ModelHost/Registry/ModelRegistry.h"

namespace {

class ModelRegistryTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        static std::atomic<std::uint64_t> nextDirectoryId{0};
        const std::uint64_t directoryId = nextDirectoryId.fetch_add(1);
        m_tempDirectory = std::filesystem::temp_directory_path() /
                          ("dcp-model-registry-" + std::to_string(getpid()) + "-" + std::to_string(directoryId));
        std::filesystem::create_directories(m_tempDirectory);
        m_databasePath = m_tempDirectory / "plugin.db";
    }

    void TearDown() override { std::filesystem::remove_all(m_tempDirectory); }

    void CreateDatabase(bool isEnabled = true, std::int64_t pluginId = 7)
    {
        sqlite3* database = nullptr;
        ASSERT_EQ(sqlite3_open(m_databasePath.c_str(), &database), SQLITE_OK);
        const std::string sql =
            "PRAGMA foreign_keys=ON;"
            "CREATE TABLE plugin_info(plugin_id INTEGER PRIMARY KEY,type TEXT,name TEXT,version TEXT,enabled INTEGER);"
            "CREATE TABLE model_info(plugin_id INTEGER PRIMARY KEY,function_type TEXT,theory TEXT,institution TEXT,"
            "operating_system TEXT);"
            "PRAGMA user_version=1;"
            "INSERT INTO plugin_info VALUES(" +
            std::to_string(pluginId) + ", 'model', 'known_model', '1.5', " + (isEnabled ? "1" : "0") +
            ");"
            "INSERT INTO model_info VALUES(" +
            std::to_string(pluginId) + ", 'PROPOGATION', 'RAYS', '研究所', 'KYLIN');";
        char* errorMessage = nullptr;
        ASSERT_EQ(sqlite3_exec(database, sql.c_str(), nullptr, nullptr, &errorMessage), SQLITE_OK)
            << (errorMessage == nullptr ? "" : errorMessage);
        sqlite3_free(errorMessage);
        ASSERT_EQ(sqlite3_close(database), SQLITE_OK);
    }

    dcp::ModelPackageInfo KnownPackage() const
    {
        dcp::ModelPackageInfo packageInfo;
        packageInfo.name = " known_model ";
        packageInfo.identityVersion = " V1.5 ";
        packageInfo.functionType = " PROPOGATION ";
        packageInfo.theory = " RAYS ";
        packageInfo.institution = " 研究所 ";
        packageInfo.operatingSystem = " KYLIN ";
        return packageInfo;
    }

    std::filesystem::path m_tempDirectory;
    std::filesystem::path m_databasePath;
};

TEST_F(ModelRegistryTest, ResolveKnownNormalizedModel)
{
    CreateDatabase();
    const dcp::ModelResolutionResult result = dcp::ModelRegistry(m_databasePath.string()).Resolve(KnownPackage());

    ASSERT_TRUE(result.IsResolved());
    EXPECT_EQ(result.identity->pluginId, 7);
    EXPECT_TRUE(result.differences.empty());
}

TEST_F(ModelRegistryTest, RejectUnknownModel)
{
    CreateDatabase();
    dcp::ModelPackageInfo packageInfo = KnownPackage();
    packageInfo.name = "unknown_model";

    const dcp::ModelResolutionResult result = dcp::ModelRegistry(m_databasePath.string()).Resolve(packageInfo);

    EXPECT_EQ(result.status, dcp::ModelResolutionStatus::kNotRegistered);
    EXPECT_FALSE(result.identity.has_value());
}

TEST_F(ModelRegistryTest, RejectDisabledModel)
{
    CreateDatabase(false);
    const dcp::ModelResolutionResult result = dcp::ModelRegistry(m_databasePath.string()).Resolve(KnownPackage());

    EXPECT_EQ(result.status, dcp::ModelResolutionStatus::kDisabled);
    EXPECT_FALSE(result.identity.has_value());
}

struct FieldMismatchCase
{
    const char* testName;
    std::string dcp::ModelPackageInfo::* field;
    const char* fieldName;
    const char* actualValue;
    const char* baselineValue;
};

class ModelRegistryFieldMismatchTest : public ModelRegistryTest, public ::testing::WithParamInterface<FieldMismatchCase>
{
};

TEST_P(ModelRegistryFieldMismatchTest, RejectSingleFieldMismatchAndReportDifference)
{
    const FieldMismatchCase& mismatchCase = GetParam();
    CreateDatabase();
    dcp::ModelPackageInfo packageInfo = KnownPackage();
    packageInfo.*(mismatchCase.field) = mismatchCase.actualValue;

    const dcp::ModelResolutionResult result = dcp::ModelRegistry(m_databasePath.string()).Resolve(packageInfo);

    ASSERT_EQ(result.status, dcp::ModelResolutionStatus::kFieldMismatch);
    ASSERT_EQ(result.differences.size(), 1U);
    EXPECT_EQ(result.differences.front().fieldName, mismatchCase.fieldName);
    EXPECT_EQ(result.differences.front().actualValue, mismatchCase.actualValue);
    EXPECT_EQ(result.differences.front().baselineValue, mismatchCase.baselineValue);
}

INSTANTIATE_TEST_SUITE_P(
    IdentityFields, ModelRegistryFieldMismatchTest,
    ::testing::Values(
        FieldMismatchCase{"IdentityVersion", &dcp::ModelPackageInfo::identityVersion, "identity_version", "2.0", "1.5"},
        FieldMismatchCase{"FunctionType", &dcp::ModelPackageInfo::functionType, "function_type", "REFLECTION",
                          "PROPOGATION"},
        FieldMismatchCase{"Theory", &dcp::ModelPackageInfo::theory, "theory", "NORMAL_MODE", "RAYS"},
        FieldMismatchCase{"Institution", &dcp::ModelPackageInfo::institution, "institution", "其他研究所", "研究所"},
        FieldMismatchCase{"OperatingSystem", &dcp::ModelPackageInfo::operatingSystem, "operating_system", "LINUX",
                          "KYLIN"}),
    [](const ::testing::TestParamInfo<FieldMismatchCase>& testInfo) { return testInfo.param.testName; });

TEST_F(ModelRegistryTest, ReportAllFieldDifferencesTogether)
{
    CreateDatabase();
    dcp::ModelPackageInfo packageInfo = KnownPackage();
    packageInfo.identityVersion = "2.0";
    packageInfo.functionType = "REFLECTION";
    packageInfo.theory = "NORMAL_MODE";
    packageInfo.institution = "其他研究所";
    packageInfo.operatingSystem = "LINUX";

    const dcp::ModelResolutionResult result = dcp::ModelRegistry(m_databasePath.string()).Resolve(packageInfo);

    ASSERT_EQ(result.status, dcp::ModelResolutionStatus::kFieldMismatch);
    ASSERT_EQ(result.differences.size(), 5U);
    const std::vector<std::string> expectedFieldNames = {"identity_version", "function_type", "theory", "institution",
                                                         "operating_system"};
    for (std::size_t i = 0; i < expectedFieldNames.size(); ++i) {
        EXPECT_EQ(result.differences[i].fieldName, expectedFieldNames[i]);
    }
}

TEST_F(ModelRegistryTest, RejectMissingDatabaseWithoutCreatingIt)
{
    const dcp::ModelResolutionResult result = dcp::ModelRegistry(m_databasePath.string()).Resolve(KnownPackage());

    EXPECT_EQ(result.status, dcp::ModelResolutionStatus::kDatabaseUnavailable);
    EXPECT_FALSE(std::filesystem::exists(m_databasePath));
}

TEST_F(ModelRegistryTest, RejectInvalidSchemaVersion)
{
    sqlite3* database = nullptr;
    ASSERT_EQ(sqlite3_open(m_databasePath.c_str(), &database), SQLITE_OK);
    ASSERT_EQ(sqlite3_exec(database, "PRAGMA user_version=2;", nullptr, nullptr, nullptr), SQLITE_OK);
    ASSERT_EQ(sqlite3_close(database), SQLITE_OK);

    const dcp::ModelResolutionResult result = dcp::ModelRegistry(m_databasePath.string()).Resolve(KnownPackage());

    EXPECT_EQ(result.status, dcp::ModelResolutionStatus::kSchemaIncompatible);
}

TEST_F(ModelRegistryTest, RejectNonPositivePluginId)
{
    CreateDatabase(true, 0);
    const dcp::ModelResolutionResult result = dcp::ModelRegistry(m_databasePath.string()).Resolve(KnownPackage());

    EXPECT_EQ(result.status, dcp::ModelResolutionStatus::kInvalidPluginId);
}

}  // namespace
