/**
 * @file ModelExecutorTest.cpp
 * @brief ModelExecutor 单元测试
 */

#include <cstddef>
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
        fs::remove_all(m_tempDir);
        m_modelDir = m_tempDir / "model";
        m_libDir = m_modelDir / "lib";
        fs::create_directories(m_libDir);
        fs::copy_file(DCP_TEST_ALGO_SO_PATH, m_libDir / "libtest_algo.so", fs::copy_options::overwrite_existing);
        m_dbPath = m_tempDir / "plugin.db";
        CreateDatabase();
    }

    void TearDown() override { fs::remove_all(m_tempDir); }

    void WriteModelInfo(const std::string& name = "test_model", const std::string& modelVersion = "V1.5",
                        const std::string& functionName = "SolveTestStringRef",
                        const std::string& signature = "string_ref", bool includeSignature = true,
                        std::size_t maxPayloadBytes = 16 * 1024 * 1024, std::size_t maxResultBytes = 32 * 1024 * 1024)
    {
        std::ofstream file(m_modelDir / "model_info.json");
        file << "{\n"
             << "  \"name\": \"" << name << "\",\n"
             << "  \"model_version\": \"" << modelVersion << "\",\n"
             << "  \"version\": \"V1.1\",\n"
             << "  \"function_type\": \"PROPOGATION\",\n"
             << "  \"theory\": [\"RAYS\"],\n"
             << "  \"institution\": \"研究所\",\n"
             << "  \"operating_system\": \"KYLIN\",\n"
             << "  \"dynamic_link_lib_name\": \"libtest_algo.so\",\n"
             << "  \"calc_function_name\": \"" << functionName << "\",\n";
        if (includeSignature) {
            file << "  \"calc_func_signature\": \"" << signature << "\",\n";
        }
        file << "  \"max_payload_bytes\": " << maxPayloadBytes << ",\n"
             << "  \"max_result_bytes\": " << maxResultBytes << ",\n"
             << "  \"function\": [\"PROPOGATION_TL\"]\n"
             << "}\n";
    }

    void CreateDatabase()
    {
        sqlite3* database = nullptr;
        ASSERT_EQ(SQLITE_OK, sqlite3_open(m_dbPath.string().c_str(), &database));
        const char* schema =
            "CREATE TABLE plugin("
            "type TEXT,subtype TEXT,id INTEGER,name TEXT,"
            "package_version TEXT,enabled INTEGER,PRIMARY KEY(type,subtype,id));"
            "PRAGMA user_version=5;";
        ASSERT_EQ(SQLITE_OK, sqlite3_exec(database, schema, nullptr, nullptr, nullptr));
        sqlite3_exec(database, "INSERT INTO plugin VALUES('model','',7,'test_model','1.5',1);", nullptr, nullptr,
                     nullptr);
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
    const auto& identity = executor->Identity();
    EXPECT_EQ(identity.key, (PluginKey{PluginKind::kModel, "", 7}));
    EXPECT_EQ(identity.name, "test_model");
}

TEST_F(ModelExecutorTest, LoadWithoutIdentityResolution)
{
    WriteModelInfo();
    std::string error;
    auto executor = ModelExecutor::Load(m_modelDir, nullptr, error);

    ASSERT_NE(executor, nullptr) << error;
    EXPECT_EQ(executor->Identity().key.id, 0);
    EXPECT_EQ(executor->ModelName(), "test_model");
    EXPECT_EQ(executor->RuntimeVersion(), "1.1");
}

TEST_F(ModelExecutorTest, LoadFailsForLibraryPathEscape)
{
    // dynamic_link_lib_name 含 .. 组件：必须在加载前拒绝，不允许 dlopen 包外任意 .so
    WriteModelInfo();
    {
        std::ofstream file(m_modelDir / "model_info.json");
        file << "{\n"
             << "  \"name\": \"test_model\",\n"
             << "  \"model_version\": \"V1.5\",\n"
             << "  \"version\": \"V1.1\",\n"
             << "  \"dynamic_link_lib_name\": \"../../libtest_algo.so\",\n"
             << "  \"calc_function_name\": \"SolveTestStringRef\",\n"
             << "  \"calc_func_signature\": \"string_ref\",\n"
             << "  \"max_payload_bytes\": 16777216,\n"
             << "  \"max_result_bytes\": 33554432,\n"
             << "  \"function\": [\"PROPOGATION_TL\"]\n"
             << "}\n";
    }
    std::string error;
    auto executor = ModelExecutor::Load(m_modelDir, nullptr, error);

    EXPECT_EQ(executor, nullptr);
    EXPECT_FALSE(error.empty());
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

TEST_F(ModelExecutorTest, ExecuteWithStringRef)
{
    WriteModelInfo();
    std::string error;
    auto executor = ModelExecutor::Load(m_modelDir, nullptr, error);
    ASSERT_NE(executor, nullptr) << error;

    const auto result = executor->Execute(R"({"value":42})");
    ASSERT_TRUE(result.success) << result.errorMessage;
    EXPECT_EQ(result.resultJson, R"({"echo":{"value":42}})");
}

TEST_F(ModelExecutorTest, ExecuteWithCstr)
{
    WriteModelInfo("test_model", "V1.5", "SolveTestCstr", "cstr");
    std::string error;
    auto executor = ModelExecutor::Load(m_modelDir, nullptr, error);
    ASSERT_NE(executor, nullptr) << error;

    const auto result = executor->Execute(R"({"value":42})");
    ASSERT_TRUE(result.success) << result.errorMessage;
    EXPECT_EQ(result.resultJson, R"({"echo":{"value":42}})");
}

TEST_F(ModelExecutorTest, MissingSignatureDefaultsToStringRef)
{
    WriteModelInfo("test_model", "V1.5", "SolveTestStringRef", "", false);
    std::string error;
    auto executor = ModelExecutor::Load(m_modelDir, nullptr, error);
    ASSERT_NE(executor, nullptr) << error;

    EXPECT_TRUE(executor->Execute(R"({"value":1})").success);
}

TEST_F(ModelExecutorTest, FunctionNameIsResolvedFromModelInfo)
{
    WriteModelInfo("test_model", "V1.5", "SolveAlternateStringRef");
    std::string error;
    auto executor = ModelExecutor::Load(m_modelDir, nullptr, error);
    ASSERT_NE(executor, nullptr) << error;

    const auto result = executor->Execute(R"({"value":1})");
    ASSERT_TRUE(result.success) << result.errorMessage;
    EXPECT_EQ(result.resultJson, R"({"alternate":{"value":1}})");
}

TEST_F(ModelExecutorTest, LoadFailsForUnknownFunction)
{
    WriteModelInfo("test_model", "V1.5", "MissingFunction");
    std::string error;
    auto executor = ModelExecutor::Load(m_modelDir, nullptr, error);

    EXPECT_EQ(executor, nullptr);
    EXPECT_NE(error.find("dlsym"), std::string::npos);
}

TEST_F(ModelExecutorTest, LoadFailsForUnknownSignature)
{
    WriteModelInfo("test_model", "V1.5", "SolveTestStringRef", "unknown");
    std::string error;
    auto executor = ModelExecutor::Load(m_modelDir, nullptr, error);

    EXPECT_EQ(executor, nullptr);
    EXPECT_EQ(error, "不支持的 calc_func_signature: unknown");
}

TEST_F(ModelExecutorTest, ExecuteRejectsOversizedPayload)
{
    WriteModelInfo("test_model", "V1.5", "SolveTestStringRef", "string_ref", true, 8);
    std::string error;
    auto executor = ModelExecutor::Load(m_modelDir, nullptr, error);
    ASSERT_NE(executor, nullptr) << error;

    const auto result = executor->Execute(R"({"value":42})");
    EXPECT_FALSE(result.success);
    EXPECT_EQ(result.errorMessage, "请求载荷超过插件限制");
}

TEST_F(ModelExecutorTest, ExecuteRejectsOversizedResult)
{
    WriteModelInfo("test_model", "V1.5", "SolveLargeStringRef", "string_ref", true, 16 * 1024 * 1024, 32);
    std::string error;
    auto executor = ModelExecutor::Load(m_modelDir, nullptr, error);
    ASSERT_NE(executor, nullptr) << error;

    const auto result = executor->Execute("{}");
    EXPECT_FALSE(result.success);
    EXPECT_EQ(result.errorMessage, "模型结果超过大小限制");
}

TEST_F(ModelExecutorTest, ExecuteReturnsAlgorithmError)
{
    WriteModelInfo("test_model", "V1.5", "SolveErrorStringRef");
    std::string error;
    auto executor = ModelExecutor::Load(m_modelDir, nullptr, error);
    ASSERT_NE(executor, nullptr) << error;

    const auto result = executor->Execute("{}");
    EXPECT_FALSE(result.success);
    EXPECT_EQ(result.errorMessage, "算法返回错误码 17");
}

TEST_F(ModelExecutorTest, ExecuteContainsAlgorithmException)
{
    WriteModelInfo("test_model", "V1.5", "SolveThrowingStringRef");
    std::string error;
    auto executor = ModelExecutor::Load(m_modelDir, nullptr, error);
    ASSERT_NE(executor, nullptr) << error;

    const auto result = executor->Execute("{}");
    EXPECT_FALSE(result.success);
    EXPECT_EQ(result.errorMessage, "模型执行异常");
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
