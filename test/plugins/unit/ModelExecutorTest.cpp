/**
 * @file ModelExecutorTest.cpp
 * @brief ModelExecutor 单元测试
 */

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>

#include <gtest/gtest.h>
#include <sqlite3.h>

#include "plugins/Model/Executor/ModelExecutor.h"

namespace dcp::plugin {
namespace {

namespace fs = std::filesystem;

#ifndef DCP_TEST_ALGO_SO_PATH
#define DCP_TEST_ALGO_SO_PATH "libtest_algo.so"
#endif

class ModelExecutorTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_tempDir = fs::temp_directory_path() / "dcp_model_executor_test";
        fs::create_directories(m_tempDir);
        m_modelDir = m_tempDir / "model";
        m_libDir = m_modelDir / "lib";
        fs::create_directories(m_libDir);
        fs::copy_file(DCP_TEST_ALGO_SO_PATH, m_libDir / "libtest_algo.so",
                      fs::copy_options::overwrite_existing);
        m_dbPath = m_tempDir / "plugin.db";
        CreateDatabase();
    }

    void TearDown() override { fs::remove_all(m_tempDir); }

    void WriteModelInfo(const std::string& name = "test_model", const std::string& modelVersion = "V1.5")
    {
        std::ofstream file(m_modelDir / "model_info.json");
        file << R"({
            "name": ")" << name << R"(",
            "model_version": ")" << modelVersion << R"(",
            "version": "V1.1",
            "function_type": "PROPOGATION",
            "theory": ["RAYS"],
            "institution": "研究所",
            "operating_system": "KYLIN",
            "dynamic_link_lib_name": "libtest_algo.so",
            "calc_function_name": "DcpGetModelApiV1",
            "calc_func_signature": "dcp_model_api_v1",
            "function": ["PROPOGATION_TL"]
        })";
    }

    void WriteStringRefModelInfo()
    {
        std::ofstream file(m_modelDir / "model_info.json");
        file << R"({
            "name": "test_model",
            "model_version": "V1.5",
            "version": "V1.1",
            "function_type": "PROPOGATION",
            "theory": ["RAYS"],
            "institution": "研究所",
            "operating_system": "KYLIN",
            "dynamic_link_lib_name": "libtest_algo.so",
            "calc_function_name": "SolveTestStringRef",
            "calc_func_signature": "string_ref",
            "function": ["PROPOGATION_TL"]
        })";
    }

    void CreateDatabase()
    {
        sqlite3* database = nullptr;
        ASSERT_EQ(SQLITE_OK, sqlite3_open(m_dbPath.string().c_str(), &database));
        const char* schema =
            "CREATE TABLE plugin_info("
            "plugin_id INTEGER PRIMARY KEY,type TEXT,name TEXT,version TEXT,enabled INTEGER);"
            "CREATE TABLE model_info("
            "plugin_id INTEGER PRIMARY KEY,function_type TEXT,theory TEXT,institution TEXT,operating_system TEXT);"
            "PRAGMA user_version=3;";
        ASSERT_EQ(SQLITE_OK, sqlite3_exec(database, schema, nullptr, nullptr, nullptr));
        sqlite3_exec(database,
                     "INSERT INTO plugin_info VALUES(7,'model','test_model','1.5',1);"
                     "INSERT INTO model_info VALUES(7,'PROPOGATION','RAYS','研究所','KYLIN');",
                     nullptr, nullptr, nullptr);
        sqlite3_close(database);
    }

    fs::path m_tempDir;
    fs::path m_modelDir;
    fs::path m_libDir;
    fs::path m_dbPath;
};

TEST_F(ModelExecutorTest, LoadWithIdentityResolution)
{
    WriteModelInfo();
    PluginIdentityResolver resolver(m_dbPath);
    std::string error;
    auto executor = ModelExecutor::Load(m_modelDir, &resolver, error);

    ASSERT_NE(executor, nullptr) << error;
    const auto& descriptor = executor->Descriptor();
    EXPECT_EQ(descriptor.identity.pluginId, 7);
    EXPECT_EQ(descriptor.identity.kind, PluginKind::kModel);
    EXPECT_EQ(descriptor.identity.name, "test_model");
    EXPECT_FALSE(descriptor.contractDigest.empty());
    EXPECT_FALSE(descriptor.modelInfoJson.empty());
    ASSERT_EQ(descriptor.capabilities.size(), 1U);
    EXPECT_EQ(descriptor.capabilities[0], "PROPOGATION_TL");
}

TEST_F(ModelExecutorTest, LoadWithoutIdentityResolution)
{
    WriteModelInfo();
    std::string error;
    auto executor = ModelExecutor::Load(m_modelDir, nullptr, error);

    ASSERT_NE(executor, nullptr) << error;
    EXPECT_EQ(executor->Descriptor().identity.pluginId, 0);
    EXPECT_EQ(executor->ModelName(), "test_model");
    EXPECT_EQ(executor->RuntimeVersion(), "1.1");
}

TEST_F(ModelExecutorTest, LoadFailsForUnknownModel)
{
    WriteModelInfo("unknown_model");
    PluginIdentityResolver resolver(m_dbPath);
    std::string error;
    auto executor = ModelExecutor::Load(m_modelDir, &resolver, error);

    EXPECT_EQ(executor, nullptr);
    EXPECT_FALSE(error.empty());
}

TEST_F(ModelExecutorTest, LoadFailsForMissingModelInfo)
{
    PluginIdentityResolver resolver(m_dbPath);
    std::string error;
    auto executor = ModelExecutor::Load(m_modelDir, &resolver, error);

    EXPECT_EQ(executor, nullptr);
    EXPECT_FALSE(error.empty());
}

TEST_F(ModelExecutorTest, ExecuteWithStringRefAbi)
{
    WriteStringRefModelInfo();
    std::string error;
    auto executor = ModelExecutor::Load(m_modelDir, nullptr, error);
    ASSERT_NE(executor, nullptr) << error;

    const auto result = executor->Execute(R"({"value":42})");
    ASSERT_TRUE(result.success) << result.errorMessage;
    EXPECT_FALSE(result.resultJson.empty());
}

TEST_F(ModelExecutorTest, ExecuteRejectsOversizedPayload)
{
    WriteStringRefModelInfo();
    std::string error;
    auto executor = ModelExecutor::Load(m_modelDir, nullptr, error);
    ASSERT_NE(executor, nullptr) << error;

    const std::string oversizedPayload(32 * 1024 * 1024, 'x');
    const auto result = executor->Execute(oversizedPayload);
    EXPECT_FALSE(result.success);
    EXPECT_EQ(result.errorMessage, "请求载荷超过插件限制");
}

TEST_F(ModelExecutorTest, HealthyReturnsTrueForStringRefAbi)
{
    WriteStringRefModelInfo();
    std::string error;
    auto executor = ModelExecutor::Load(m_modelDir, nullptr, error);
    ASSERT_NE(executor, nullptr) << error;

    std::string healthError;
    EXPECT_TRUE(executor->Healthy(healthError));
}

TEST_F(ModelExecutorTest, AccessorsReturnParsedValues)
{
    WriteModelInfo();
    std::string error;
    auto executor = ModelExecutor::Load(m_modelDir, nullptr, error);
    ASSERT_NE(executor, nullptr) << error;

    EXPECT_EQ(executor->RuntimeVersion(), "1.1");
    EXPECT_EQ(executor->ModelName(), "test_model");
    EXPECT_EQ(executor->MaxPayloadBytes(), 16U * 1024 * 1024);
    EXPECT_EQ(executor->MaxConcurrency(), 1U);
    EXPECT_EQ(executor->MaxQueueDepth(), 64U);
}

}  // namespace
}  // namespace dcp::plugin
