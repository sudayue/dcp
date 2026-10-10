/**
 * @file ModelExecutorTest.cpp
 * @brief ModelExecutor 单元测试
 */

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>

#include <gtest/gtest.h>

#include "plugins/model/ModelExecutor.h"
#include "support/PluginRequest.h"

namespace dcp::plugin {
using dcp::execution_contract::ExecutionFailure;
using ExecutionSuccess = dcp::plugin::ExecutorSuccess;
namespace {

ExecutorOutcome Execute(ModelExecutor& executor, std::string payload)
{
    return executor.Execute(test::MakePluginRequest(std::move(payload)), {});
}

namespace fs = std::filesystem;

std::unique_ptr<ModelExecutor> LoadExecutor(const fs::path& directory, std::string& error)
{
    auto package = ModelPackage::Read(directory, error);
    if (!package) {
        return nullptr;
    }
    return ModelExecutor::Load(*package, error);
}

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
    }

    void TearDown() override { fs::remove_all(m_tempDir); }

    void WriteModelInfo(
        const std::string& name = "test_model", const std::string& modelVersion = "V1.5",
        const std::string& functionName = "SolveTestStringRef", const std::string& signature = "string_ref",
        bool includeSignature = true, std::size_t maxPayloadBytes = 16 * 1024 * 1024,
        std::size_t maxResultBytes = 32 * 1024 * 1024
    )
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

    fs::path m_tempDir;
    fs::path m_modelDir;
    fs::path m_libDir;
};

TEST_F(ModelExecutorTest, LoadsValidatedPackageAndLibrary)
{
    WriteModelInfo();
    std::string error;
    auto executor = LoadExecutor(m_modelDir, error);

    ASSERT_NE(executor, nullptr) << error;
}

TEST_F(ModelExecutorTest, LoadedExecutorOwnsLibraryAndFrozenLimitsBeyondPackageLifetime)
{
    WriteModelInfo("test_model", "V1.5", "SolveTestStringRef", "string_ref", true, 16, 24);
    std::string error;
    auto package = ModelPackage::Read(m_modelDir, error);
    ASSERT_TRUE(package) << error;
    if (!package) {
        return;
    }
    auto executor = ModelExecutor::Load(*package, error);
    ASSERT_NE(executor, nullptr) << error;
    package->maxPayloadBytes = 1;
    package->maxResultBytes = 1;
    package.reset();

    const auto result = Execute(*executor, "{}");
    ASSERT_TRUE(result.IsSucceeded()) << result.message;
    EXPECT_EQ(std::get<ExecutionSuccess>(result.value).result.bytes, R"({"echo":{}})");
    EXPECT_EQ(Execute(*executor, R"({"value":1234567})").message, "请求载荷超过插件限制");
    EXPECT_EQ(Execute(*executor, R"({"value":123456})").message, "模型结果超过大小限制");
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
    auto executor = LoadExecutor(m_modelDir, error);

    EXPECT_EQ(executor, nullptr);
    EXPECT_FALSE(error.empty());
}

TEST_F(ModelExecutorTest, LoadFailsForMissingModelInfo)
{
    std::string error;
    auto executor = LoadExecutor(m_modelDir, error);

    EXPECT_EQ(executor, nullptr);
    EXPECT_FALSE(error.empty());
}

TEST_F(ModelExecutorTest, ExecuteWithStringRef)
{
    WriteModelInfo();
    std::string error;
    auto executor = LoadExecutor(m_modelDir, error);
    ASSERT_NE(executor, nullptr) << error;

    const auto result = Execute(*executor, R"({"value":42})");
    ASSERT_TRUE(result.IsSucceeded()) << result.message;
    EXPECT_EQ(std::get<ExecutionSuccess>(result.value).result.bytes, R"({"echo":{"value":42}})");
    EXPECT_EQ(std::get<ExecutionSuccess>(result.value).result.schema.id, "model.json");
    EXPECT_EQ(std::get<ExecutionSuccess>(result.value).result.schema.version, 1);
    EXPECT_EQ(
        std::get<ExecutionSuccess>(result.value).result.schema.encoding, execution_contract::PayloadEncoding::kJson
    );
}

TEST_F(ModelExecutorTest, ExecuteWithCstr)
{
    WriteModelInfo("test_model", "V1.5", "SolveTestCstr", "cstr");
    std::string error;
    auto executor = LoadExecutor(m_modelDir, error);
    ASSERT_NE(executor, nullptr) << error;

    const auto result = Execute(*executor, R"({"value":42})");
    ASSERT_TRUE(result.IsSucceeded()) << result.message;
    EXPECT_EQ(std::get<ExecutionSuccess>(result.value).result.bytes, R"({"echo":{"value":42}})");
    EXPECT_EQ(std::get<ExecutionSuccess>(result.value).result.schema.id, "model.json");
    EXPECT_EQ(std::get<ExecutionSuccess>(result.value).result.schema.version, 1);
    EXPECT_EQ(
        std::get<ExecutionSuccess>(result.value).result.schema.encoding, execution_contract::PayloadEncoding::kJson
    );
}

TEST_F(ModelExecutorTest, MissingSignatureDefaultsToStringRef)
{
    WriteModelInfo("test_model", "V1.5", "SolveTestStringRef", "", false);
    std::string error;
    auto executor = LoadExecutor(m_modelDir, error);
    ASSERT_NE(executor, nullptr) << error;

    EXPECT_TRUE(Execute(*executor, R"({"value":1})").IsSucceeded());
}

TEST_F(ModelExecutorTest, FunctionNameIsResolvedFromModelInfo)
{
    WriteModelInfo("test_model", "V1.5", "SolveAlternateStringRef");
    std::string error;
    auto executor = LoadExecutor(m_modelDir, error);
    ASSERT_NE(executor, nullptr) << error;

    const auto result = Execute(*executor, R"({"value":1})");
    ASSERT_TRUE(result.IsSucceeded()) << result.message;
    EXPECT_EQ(std::get<ExecutionSuccess>(result.value).result.bytes, R"({"alternate":{"value":1}})");
}

TEST_F(ModelExecutorTest, LoadFailsForUnknownFunction)
{
    WriteModelInfo("test_model", "V1.5", "MissingFunction");
    std::string error;
    auto executor = LoadExecutor(m_modelDir, error);

    EXPECT_EQ(executor, nullptr);
    EXPECT_NE(error.find("dlsym"), std::string::npos);
}

TEST_F(ModelExecutorTest, LoadFailsForUnknownSignature)
{
    WriteModelInfo("test_model", "V1.5", "SolveTestStringRef", "unknown");
    std::string error;
    auto executor = LoadExecutor(m_modelDir, error);

    EXPECT_EQ(executor, nullptr);
    EXPECT_EQ(error, "不支持的 calc_func_signature: unknown");
}

TEST_F(ModelExecutorTest, ExecuteRejectsOversizedPayload)
{
    WriteModelInfo("test_model", "V1.5", "SolveTestStringRef", "string_ref", true, 8);
    std::string error;
    auto executor = LoadExecutor(m_modelDir, error);
    ASSERT_NE(executor, nullptr) << error;

    const auto result = Execute(*executor, R"({"value":42})");
    EXPECT_FALSE(result.IsSucceeded());
    EXPECT_EQ(result.message, "请求载荷超过插件限制");
}

TEST_F(ModelExecutorTest, ExecuteRejectsOversizedResult)
{
    WriteModelInfo("test_model", "V1.5", "SolveLargeStringRef", "string_ref", true, 16 * 1024 * 1024, 32);
    std::string error;
    auto executor = LoadExecutor(m_modelDir, error);
    ASSERT_NE(executor, nullptr) << error;

    const auto result = Execute(*executor, "{}");
    EXPECT_FALSE(result.IsSucceeded());
    EXPECT_EQ(result.message, "模型结果超过大小限制");
}

TEST_F(ModelExecutorTest, ExecuteReturnsAlgorithmError)
{
    WriteModelInfo("test_model", "V1.5", "SolveErrorStringRef");
    std::string error;
    auto executor = LoadExecutor(m_modelDir, error);
    ASSERT_NE(executor, nullptr) << error;

    const auto result = Execute(*executor, "{}");
    EXPECT_FALSE(result.IsSucceeded());
    EXPECT_EQ(result.message, "算法返回错误码 17");
    EXPECT_EQ(std::get<ExecutionFailure>(result.value).externalCode, 17);
    EXPECT_FALSE(result.IsSucceeded());
}

TEST_F(ModelExecutorTest, ExecuteContainsAlgorithmException)
{
    WriteModelInfo("test_model", "V1.5", "SolveThrowingStringRef");
    std::string error;
    auto executor = LoadExecutor(m_modelDir, error);
    ASSERT_NE(executor, nullptr) << error;

    const auto result = Execute(*executor, "{}");
    EXPECT_FALSE(result.IsSucceeded());
    EXPECT_EQ(result.message, "模型执行异常");
}

TEST_F(ModelExecutorTest, RejectsUnsupportedOperationSchemaAndEncoding)
{
    WriteModelInfo();
    std::string error;
    auto executor = LoadExecutor(m_modelDir, error);
    ASSERT_NE(executor, nullptr) << error;
    auto request = test::MakePluginRequest("{}");
    request.operation = "acoustic.tl.section";
    EXPECT_EQ(executor->Execute(request, {}).Code(), execution_contract::ExecutionCode::kInvalidArgument);
    request.operation = "model.invoke";
    request.input.SetInlineSchema({request.input.Schema().id, 2, request.input.Schema().encoding});
    EXPECT_EQ(executor->Execute(request, {}).Code(), execution_contract::ExecutionCode::kInvalidArgument);
    request.input.SetInlineSchema({request.input.Schema().id, 1, request.input.Schema().encoding});
    request.input.SetInlineSchema(
        {request.input.Schema().id, request.input.Schema().version, execution_contract::PayloadEncoding::kProtobuf}
    );
    EXPECT_EQ(executor->Execute(request, {}).Code(), execution_contract::ExecutionCode::kInvalidArgument);
}

TEST_F(ModelExecutorTest, RejectsExpiredAndStoppedCallsBeforeInvokingAlgorithm)
{
    WriteModelInfo();
    std::string error;
    auto executor = LoadExecutor(m_modelDir, error);
    ASSERT_NE(executor, nullptr) << error;
    auto request = test::MakePluginRequest("{}");
    PluginExecutionContext context;
    context.deadline = std::chrono::steady_clock::now() - std::chrono::seconds(1);
    EXPECT_EQ(executor->Execute(request, context).Code(), execution_contract::ExecutionCode::kTimeout);
    context.deadline = std::chrono::steady_clock::time_point::max();
    context.stopRequested = [] { return true; };
    EXPECT_EQ(executor->Execute(request, context).Code(), execution_contract::ExecutionCode::kUnavailable);
}

TEST_F(ModelExecutorTest, ValidatesJsonInModelBoundary)
{
    WriteModelInfo();
    std::string error;
    auto executor = LoadExecutor(m_modelDir, error);
    ASSERT_NE(executor, nullptr) << error;
    for (const auto* payload : {"", "   ", "invalid", "{\"a\":}", "{}extra", "{}{}", "[1,]"}) {
        EXPECT_EQ(Execute(*executor, payload).Code(), execution_contract::ExecutionCode::kInvalidArgument) << payload;
    }
}

TEST_F(ModelExecutorTest, AcceptsAnyValidJsonInputAndSuccessfulOutput)
{
    WriteModelInfo("test_model", "V1.5", "SolvePassthroughStringRef");
    std::string error;
    auto executor = LoadExecutor(m_modelDir, error);
    ASSERT_NE(executor, nullptr) << error;
    for (const auto* payload : {"{}", "[]", "[1,2,3]", "42", "\"str\"", "true", "false", "null", "  [1]\r\n"}) {
        const auto result = Execute(*executor, payload);
        ASSERT_TRUE(result.IsSucceeded()) << payload << ": " << result.message;
        EXPECT_EQ(std::get<ExecutionSuccess>(result.value).result.bytes, payload);
        EXPECT_EQ(std::get<ExecutionSuccess>(result.value).result.schema.id, "model.json");
    }
}

TEST_F(ModelExecutorTest, RejectsAlgorithmSuccessContainingNonJsonOutput)
{
    WriteModelInfo("test_model", "V1.5", "SolveLargeStringRef");
    std::string error;
    auto executor = LoadExecutor(m_modelDir, error);
    ASSERT_NE(executor, nullptr) << error;
    const auto result = Execute(*executor, "{}");
    EXPECT_EQ(result.Code(), execution_contract::ExecutionCode::kExecutionFailed);
    EXPECT_FALSE(result.IsSucceeded());
    EXPECT_NE(result.message.find("合法 JSON"), std::string::npos);
}

}  // namespace
}  // namespace dcp::plugin
