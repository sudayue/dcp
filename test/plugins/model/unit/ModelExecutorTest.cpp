/**
 * @file ModelExecutorTest.cpp
 * @brief ModelExecutor 单元测试
 */

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <variant>

#include <gtest/gtest.h>

#include "plugins/framework/execution/ComputeRuntime.h"
#include "plugins/framework/execution/PluginRuntime.h"
#include "plugins/model/ModelExecutor.h"
#include "support/AsyncExecution.h"
#include "support/ExecutionFixture.h"
#include "support/PluginRequest.h"

namespace dcp::plugin {
using dcp::execution_contract::ExecutionFailure;
using ExecutionSuccess = dcp::plugin::ExecutorSuccess;
namespace {

ExecutorOutcome Execute(ModelExecutor& executor, std::string payload)
{
    return executor.Execute(test::MakePluginRequest(std::move(payload)), {});
}

ComputeRuntimeOptions ComputeOptions(const ModelPackage& package)
{
    ComputeRuntimeOptions options;
    options.instanceId = test::kTestInstanceId;
    options.maxQueued = 1;
    options.maxPayloadSize = package.maxPayloadSize;
    options.maxResultSize = package.maxResultSize;
    options.executionTimeout = std::chrono::milliseconds(0);
    return options;
}

ExecutorOutcome Execute(ComputeRuntime& runtime, std::string payload)
{
    auto future = test::StartCalculate(runtime, test::MakePluginRequest(std::move(payload)));
    if (future.wait_for(std::chrono::seconds(2)) != std::future_status::ready) {
        ADD_FAILURE() << "模型 Compute 入口未在期限内交付结果";
        runtime.RequestStop();
        return ExecutorOutcome::Failed(execution_contract::ExecutionCode::kTimeout, "模型测试等待完成超时");
    }
    return future.get();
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
        const std::string& functionName = "SolveTestStringRef", const std::string& signature = "string_ref",
        bool includeSignature = true, std::size_t maxPayloadSize = 16 * 1024 * 1024,
        std::size_t maxResultSize = 32 * 1024 * 1024
    )
    {
        std::ofstream file(m_modelDir / "model_info.json");
        file << "{\n"
             << "  \"name\": \"test_model\",\n"
             << "  \"model_version\": \"V1.5\",\n"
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
        file << "  \"max_payload_bytes\": " << maxPayloadSize << ",\n"
             << "  \"max_result_bytes\": " << maxResultSize << ",\n"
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
    WriteModelInfo("SolveTestStringRef", "string_ref", true, 16, 24);
    std::string error;
    auto package = ModelPackage::Read(m_modelDir, error);
    ASSERT_TRUE(package) << error;
    if (!package) {
        return;
    }
    auto executor = ModelExecutor::Load(*package, error);
    ASSERT_NE(executor, nullptr) << error;
    const auto options = ComputeOptions(*package);
    package->maxPayloadSize = 1;
    package->maxResultSize = 1;
    package.reset();

    ComputeRuntime runtime(std::move(executor), options);
    const auto result = Execute(runtime, "{}");
    ASSERT_TRUE(result.IsSucceeded()) << result.message;
    EXPECT_EQ(std::get<ExecutionSuccess>(result.value).result, R"({"echo":{}})");
    EXPECT_EQ(Execute(runtime, R"({"value":1234567})").message, "输入载荷超过 Runtime 限制");
    EXPECT_EQ(Execute(runtime, R"({"value":123456})").message, "模型结果超过大小限制");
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
    EXPECT_EQ(std::get<ExecutionSuccess>(result.value).result, R"({"echo":{"value":42}})");
}

TEST_F(ModelExecutorTest, FixedCstrResultLimitRejectsOversizedOutput)
{
    WriteModelInfo("SolveTestCstr", "cstr", true, 16, 10);
    std::string error;
    auto executor = LoadExecutor(m_modelDir, error);
    ASSERT_NE(executor, nullptr) << error;
    const auto result = Execute(*executor, "{}");
    EXPECT_EQ(result.Code(), execution_contract::ExecutionCode::kExecutionFailed);
    EXPECT_EQ(result.message, "模型结果超过大小限制");
}

TEST_F(ModelExecutorTest, ExecuteWithCstr)
{
    WriteModelInfo("SolveTestCstr", "cstr");
    std::string error;
    auto executor = LoadExecutor(m_modelDir, error);
    ASSERT_NE(executor, nullptr) << error;

    const auto result = Execute(*executor, R"({"value":42})");
    ASSERT_TRUE(result.IsSucceeded()) << result.message;
    EXPECT_EQ(std::get<ExecutionSuccess>(result.value).result, R"({"echo":{"value":42}})");
}

TEST_F(ModelExecutorTest, MissingSignatureDefaultsToStringRef)
{
    WriteModelInfo("SolveTestStringRef", "", false);
    std::string error;
    auto executor = LoadExecutor(m_modelDir, error);
    ASSERT_NE(executor, nullptr) << error;

    EXPECT_TRUE(Execute(*executor, R"({"value":1})").IsSucceeded());
}

TEST_F(ModelExecutorTest, FunctionNameIsResolvedFromModelInfo)
{
    WriteModelInfo("SolveAlternateStringRef");
    std::string error;
    auto executor = LoadExecutor(m_modelDir, error);
    ASSERT_NE(executor, nullptr) << error;

    const auto result = Execute(*executor, R"({"value":1})");
    ASSERT_TRUE(result.IsSucceeded()) << result.message;
    EXPECT_EQ(std::get<ExecutionSuccess>(result.value).result, R"({"alternate":{"value":1}})");
}

TEST_F(ModelExecutorTest, LoadFailsForUnknownFunction)
{
    WriteModelInfo("MissingFunction");
    std::string error;
    auto executor = LoadExecutor(m_modelDir, error);

    EXPECT_EQ(executor, nullptr);
    EXPECT_NE(error.find("dlsym"), std::string::npos);
}

TEST_F(ModelExecutorTest, LoadFailsForUnknownSignature)
{
    WriteModelInfo("SolveTestStringRef", "unknown");
    std::string error;
    auto executor = LoadExecutor(m_modelDir, error);

    EXPECT_EQ(executor, nullptr);
    EXPECT_EQ(error, "不支持的 calc_func_signature: unknown");
}

TEST_F(ModelExecutorTest, ComputeRejectsOversizedPayloadBeforeActualModelExecutor)
{
    WriteModelInfo("SolveTestStringRef", "string_ref", true, 8);
    std::string error;
    const auto package = ModelPackage::Read(m_modelDir, error);
    ASSERT_TRUE(package) << error;
    if (!package) {
        return;
    }
    auto executor = ModelExecutor::Load(*package, error);
    ASSERT_NE(executor, nullptr) << error;
    ComputeRuntime runtime(std::move(executor), ComputeOptions(*package));

    const auto result = Execute(runtime, R"({"value":42})");
    EXPECT_EQ(result.Code(), execution_contract::ExecutionCode::kInvalidArgument);
    EXPECT_EQ(result.message, "输入载荷超过 Runtime 限制");
    EXPECT_EQ(runtime.Snapshot().rejectedInputs, 1U);
    EXPECT_TRUE(Execute(runtime, "{}").IsSucceeded());
}

TEST_F(ModelExecutorTest, ExecuteRejectsOversizedResult)
{
    WriteModelInfo("SolveLargeStringRef", "string_ref", true, 16 * 1024 * 1024, 32);
    std::string error;
    auto executor = LoadExecutor(m_modelDir, error);
    ASSERT_NE(executor, nullptr) << error;

    const auto result = Execute(*executor, "{}");
    EXPECT_FALSE(result.IsSucceeded());
    EXPECT_EQ(result.message, "模型结果超过大小限制");
}

TEST_F(ModelExecutorTest, ExecuteReturnsAlgorithmError)
{
    WriteModelInfo("SolveErrorStringRef");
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
    WriteModelInfo("SolveThrowingStringRef");
    std::string error;
    auto executor = LoadExecutor(m_modelDir, error);
    ASSERT_NE(executor, nullptr) << error;

    const auto result = Execute(*executor, "{}");
    EXPECT_FALSE(result.IsSucceeded());
    EXPECT_EQ(result.message, "模型执行异常");
}

TEST_F(ModelExecutorTest, RuntimeRejectsUnsupportedOperationBeforeActualModelExecutor)
{
    WriteModelInfo();
    std::string error;
    const auto package = ModelPackage::Read(m_modelDir, error);
    ASSERT_TRUE(package) << error;
    if (!package) {
        return;
    }
    auto executor = ModelExecutor::Load(*package, error);
    ASSERT_NE(executor, nullptr) << error;
    auto compute = ComputeOptions(*package);
    compute.maxQueued = 0;
    compute.maxQueuedSize = 0;
    PluginRuntimeOptions options;
    options.instanceId = compute.instanceId;
    auto& definition = options.advertisement.definition;
    definition.release = {"model.propogation.1", "1.5"};
    definition.operations = {{"model.invoke", PayloadEncoding::kJson, PayloadEncoding::kJson}};
    definition.limits = {1, 0, 0, package->maxPayloadSize, package->maxResultSize};
    options.advertisement.capabilities = {{{"model.invoke", package->maxPayloadSize, package->maxResultSize}}, 1};
    ASSERT_FALSE(options.advertisement.Validate());
    options.executions = std::make_shared<ExecutionTracker>();
    options.admission = std::make_shared<RuntimeAdmission>(1, package->maxPayloadSize);
    options.activity = std::make_shared<RuntimeActivity>(1);
    options.shutdown = compute.shutdown;
    options.authorize = [](const auto&, auto&) { return std::optional<execution_contract::ExecutionOutcome>{}; };
    compute.admission = options.admission;
    compute.activity = options.activity;
    compute.enabledOperations = options.advertisement.capabilities.enabledOperations;
    PluginRuntime runtime(std::make_unique<ComputeRuntime>(std::move(executor), compute), nullptr, options);
    execution_contract::ExecutionAssignment metadata;
    metadata.selection = {definition.release, "acoustic.tl.section"};
    metadata.binding = {"task", "task", "control", "node", options.instanceId};
    metadata.requestId = "unsupported-operation";
    const auto prepared =
        runtime.PrepareTask(std::move(metadata), 2, std::chrono::steady_clock::now() + std::chrono::seconds(2));
    ASSERT_TRUE(std::holds_alternative<TaskOutcome>(prepared));
    const auto& rejected = std::get<TaskOutcome>(prepared);
    EXPECT_EQ(rejected.Code(), execution_contract::ExecutionCode::kInvalidArgument);
    EXPECT_TRUE(rejected.WasNotStarted());
    EXPECT_EQ(runtime.Snapshot().compute.running, 0U);
    runtime.RequestStop();
    EXPECT_TRUE(runtime.WaitStopped());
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
    WriteModelInfo("SolvePassthroughStringRef");
    std::string error;
    auto executor = LoadExecutor(m_modelDir, error);
    ASSERT_NE(executor, nullptr) << error;
    for (const auto* payload : {"{}", "[]", "[1,2,3]", "42", "\"str\"", "true", "false", "null", "  [1]\r\n"}) {
        const auto result = Execute(*executor, payload);
        ASSERT_TRUE(result.IsSucceeded()) << payload << ": " << result.message;
        EXPECT_EQ(std::get<ExecutionSuccess>(result.value).result, payload);
    }
}

TEST_F(ModelExecutorTest, RejectsAlgorithmSuccessContainingNonJsonOutput)
{
    WriteModelInfo("SolveLargeStringRef");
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
