/**
 * @file ModelPluginTest.cpp
 * @brief ModelPlugin 单元测试
 */

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <future>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <utility>
#include <variant>

#include <gtest/gtest.h>
#include <spdlog/sinks/ostream_sink.h>
#include <spdlog/spdlog.h>

#include "../../framework/PluginTestFixture.h"
#include "plugins/framework/api/PluginExecutionConfig.h"
#include "plugins/framework/execution/ExecutionRuntime.h"
#include "plugins/framework/execution/PluginRuntime.h"
#include "plugins/model/ModelPlugin.h"
#include "support/AsyncExecution.h"
#include "support/ExecutionFixture.h"
#include "support/PluginRequest.h"
#include "support/ScopeExit.h"

static_assert(__cplusplus >= 202002L, "Model 宿主兼容测试必须使用 C++20 或更新标准");

namespace dcp::plugin {
using dcp::execution_contract::ExecutionFailure;
using ExecutionSuccess = dcp::plugin::ExecutorSuccess;
namespace {

ExecutorOutcome Execute(ModelPlugin& executor, std::string payload)
{
    return executor.Execute(test::MakePluginRequest(std::move(payload)), {});
}

ExecutionRuntimeOptions ComputeOptions()
{
    ExecutionRuntimeOptions options;
    dcp::plugin::test_fixture::ConfigureExecution(options, [&](auto& frozen) {
        frozen.instanceId = test::kTestInstanceId;
        frozen.execution.maxQueuedTasks = 1;
        frozen.execution.executionTimeout = std::chrono::milliseconds(0);
    });
    options.admission = std::make_shared<RuntimeAdmission>(64, 64 * 1024 * 1024);
    return options;
}

ExecutorOutcome Execute(ExecutionRuntime& runtime, const EnabledOperation& operation, std::string payload)
{
    auto future = test::StartCalculate(
        runtime, PluginExecutionTask{"model-request", operation, payload::Payload(std::move(payload))}
    );
    if (future.wait_for(std::chrono::seconds(2)) != std::future_status::ready) {
        ADD_FAILURE() << "模型 Compute 入口未在期限内交付结果";
        runtime.RequestStop();
        return ExecutorOutcome::Failed(execution_contract::ExecutionCode::kTimeout, "模型测试等待完成超时");
    }
    return future.get();
}

namespace fs = std::filesystem;

std::unique_ptr<ModelPlugin> CreateInitializedPlugin(const ModelPackage& package, std::string& error)
{
    auto plugin = std::make_unique<ModelPlugin>(
        package, PluginRelease{"model.propogation.1", package.modelVersion}, package.externalName
    );
    if (!plugin->InitializeResources(PluginExecutionConfig{}, error)) {
        return nullptr;
    }
    return plugin;
}

std::unique_ptr<ModelPlugin> LoadPlugin(const fs::path& directory, std::string& error)
{
    auto package = ModelPackage::Read(directory, error);
    if (!package) {
        return nullptr;
    }
    return CreateInitializedPlugin(*package, error);
}

#ifndef DCP_TEST_ALGO_SO_PATH
#define DCP_TEST_ALGO_SO_PATH "libtest_algo.so"
#endif

class ModelPluginTest : public ::testing::Test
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

TEST_F(ModelPluginTest, LoadsValidatedPackageAndLibrary)
{
    WriteModelInfo();
    std::string error;
    auto executor = LoadPlugin(m_modelDir, error);

    ASSERT_NE(executor, nullptr) << error;
}

TEST_F(ModelPluginTest, EntityOwnsPublicationBeforeLoadingAndResourceInitializationCanFail)
{
    WriteModelInfo("MissingFunction");
    std::string error;
    auto package = ModelPackage::Read(m_modelDir, error);
    if (!package) {
        FAIL() << "模型包读取失败：" << error;
    }
    ModelPlugin plugin(*package, {"model.propogation.1", package->modelVersion}, "模型实体");
    EXPECT_EQ(plugin.Contract().release.pluginId, "model.propogation.1");
    EXPECT_EQ(plugin.DisplayName(), "模型实体");
    EXPECT_EQ(plugin.PublishedLimits().maxInputBytes, package->maxPayloadSize);
    EXPECT_EQ(Execute(plugin, "{}").Code(), execution_contract::ExecutionCode::kUnavailable);
    EXPECT_FALSE(plugin.InitializeResources(PluginExecutionConfig{}, error));
    EXPECT_NE(error.find("dlsym"), std::string::npos);
    EXPECT_TRUE(plugin.DrainResourcesUntil(std::chrono::steady_clock::now()));
}

TEST_F(ModelPluginTest, InitializedEntityKeepsPublishedLimitsAndRejectsDuplicateInitialization)
{
    WriteModelInfo();
    std::string error;
    auto package = ModelPackage::Read(m_modelDir, error);
    if (!package) {
        FAIL() << "模型包读取失败：" << error;
    }
    package->maxQueued = 0;
    ModelPlugin plugin(*package, {"model.propogation.1", package->modelVersion}, package->externalName);
    ASSERT_TRUE(plugin.InitializeResources(PluginExecutionConfig{}, error)) << error;
    EXPECT_EQ(plugin.PublishedLimits().maxQueuedTasks, 0U);
    EXPECT_EQ(plugin.PublishedLimits().maxQueuedInputBytes, 64U * 1024 * 1024);
    EXPECT_FALSE(plugin.InitializeResources(PluginExecutionConfig{}, error));
    EXPECT_EQ(error, "Model 本代动态库已初始化");
    EXPECT_TRUE(Execute(plugin, "{}").IsSucceeded());
}

TEST_F(ModelPluginTest, LoadedExecutorOwnsLibraryAndFrozenLimitsBeyondPackageLifetime)
{
    WriteModelInfo("SolveTestStringRef", "string_ref", true, 16, 24);
    std::string error;
    auto package = ModelPackage::Read(m_modelDir, error);
    ASSERT_TRUE(package) << error;
    if (!package) {
        return;
    }
    auto executor = CreateInitializedPlugin(*package, error);
    ASSERT_NE(executor, nullptr) << error;
    const auto options = ComputeOptions();
    const EnabledOperation operation{
        executor->Contract().operations.front(), package->maxPayloadSize, package->maxResultSize
    };
    package->maxPayloadSize = 1;
    package->maxResultSize = 1;
    package.reset();

    ExecutionRuntime runtime(std::move(executor), options);
    const auto result = Execute(runtime, operation, "{}");
    ASSERT_TRUE(result.IsSucceeded()) << result.message;
    EXPECT_EQ(std::get<ExecutionSuccess>(result.value).result, R"({"echo":{}})");
    EXPECT_EQ(Execute(runtime, operation, R"({"value":1234567})").message, "输入载荷超过 Runtime 限制");
    EXPECT_EQ(Execute(runtime, operation, R"({"value":123456})").message, "模型结果超过大小限制");
}

TEST_F(ModelPluginTest, LoadFailsForLibraryPathEscape)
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
             << "  \"function_type\": \"PROPOGATION\",\n"
             << "  \"calc_function_name\": \"SolveTestStringRef\",\n"
             << "  \"calc_func_signature\": \"string_ref\",\n"
             << "  \"max_payload_bytes\": 16777216,\n"
             << "  \"max_result_bytes\": 33554432,\n"
             << "  \"function\": [\"PROPOGATION_TL\"]\n"
             << "}\n";
    }
    std::string error;
    auto executor = LoadPlugin(m_modelDir, error);

    EXPECT_EQ(executor, nullptr);
    EXPECT_FALSE(error.empty());
}

TEST_F(ModelPluginTest, LoadFailsForMissingModelInfo)
{
    std::string error;
    auto executor = LoadPlugin(m_modelDir, error);

    EXPECT_EQ(executor, nullptr);
    EXPECT_FALSE(error.empty());
}

TEST_F(ModelPluginTest, ExecuteWithStringRef)
{
    WriteModelInfo();
    std::string error;
    auto executor = LoadPlugin(m_modelDir, error);
    ASSERT_NE(executor, nullptr) << error;

    const auto result = Execute(*executor, R"({"value":42})");
    ASSERT_TRUE(result.IsSucceeded()) << result.message;
    EXPECT_EQ(std::get<ExecutionSuccess>(result.value).result, R"({"echo":{"value":42}})");
}

TEST_F(ModelPluginTest, FixedCstrResultLimitRejectsOversizedOutput)
{
    WriteModelInfo("SolveTestCstr", "cstr", true, 16, 10);
    std::string error;
    auto executor = LoadPlugin(m_modelDir, error);
    ASSERT_NE(executor, nullptr) << error;
    const auto result = Execute(*executor, "{}");
    EXPECT_EQ(result.Code(), execution_contract::ExecutionCode::kExecutionFailed);
    EXPECT_EQ(result.message, "模型结果超过大小限制");
}

TEST_F(ModelPluginTest, ExecuteWithCstr)
{
    WriteModelInfo("SolveTestCstr", "cstr");
    std::string error;
    auto executor = LoadPlugin(m_modelDir, error);
    ASSERT_NE(executor, nullptr) << error;

    const auto result = Execute(*executor, R"({"value":42})");
    ASSERT_TRUE(result.IsSucceeded()) << result.message;
    EXPECT_EQ(std::get<ExecutionSuccess>(result.value).result, R"({"echo":{"value":42}})");
}

TEST_F(ModelPluginTest, Cxx20HostRoundTripsLargeUtf8ThroughCxx17Library)
{
    const auto input = R"({"text":")" + std::string(64 * 1024, 'x') + R"(海洋模型声场"})";
    const auto expected = "{\"echo\":" + input + "}";
    const std::array functions{std::pair{"SolveTestStringRef", "string_ref"}, std::pair{"SolveTestCstr", "cstr"}};
    for (const auto& [function, signature] : functions) {
        SCOPED_TRACE(signature);
        WriteModelInfo(function, signature);
        std::string error;
        auto executor = LoadPlugin(m_modelDir, error);
        ASSERT_NE(executor, nullptr) << error;

        const auto result = Execute(*executor, input);
        ASSERT_TRUE(result.IsSucceeded()) << result.message;
        EXPECT_EQ(std::get<ExecutionSuccess>(result.value).result, expected);
    }
}

TEST_F(ModelPluginTest, MissingSignatureDefaultsToStringRef)
{
    WriteModelInfo("SolveTestStringRef", "", false);
    std::string error;
    auto executor = LoadPlugin(m_modelDir, error);
    ASSERT_NE(executor, nullptr) << error;

    EXPECT_TRUE(Execute(*executor, R"({"value":1})").IsSucceeded());
}

TEST_F(ModelPluginTest, FunctionNameIsResolvedFromModelInfo)
{
    WriteModelInfo("SolveAlternateStringRef");
    std::string error;
    auto executor = LoadPlugin(m_modelDir, error);
    ASSERT_NE(executor, nullptr) << error;

    const auto result = Execute(*executor, R"({"value":1})");
    ASSERT_TRUE(result.IsSucceeded()) << result.message;
    EXPECT_EQ(std::get<ExecutionSuccess>(result.value).result, R"({"alternate":{"value":1}})");
}

TEST_F(ModelPluginTest, LoadFailsForUnknownFunction)
{
    WriteModelInfo("MissingFunction");
    std::string error;
    auto executor = LoadPlugin(m_modelDir, error);

    EXPECT_EQ(executor, nullptr);
    EXPECT_NE(error.find("dlsym"), std::string::npos);
}

TEST_F(ModelPluginTest, LoadFailsForUnknownSignature)
{
    WriteModelInfo("SolveTestStringRef", "unknown");
    std::string error;
    auto executor = LoadPlugin(m_modelDir, error);

    EXPECT_EQ(executor, nullptr);
    EXPECT_EQ(error, "不支持的 calc_func_signature: unknown");
}

TEST_F(ModelPluginTest, ComputeRejectsOversizedPayloadBeforeActualModelPlugin)
{
    WriteModelInfo("SolveTestStringRef", "string_ref", true, 8);
    std::string error;
    const auto package = ModelPackage::Read(m_modelDir, error);
    ASSERT_TRUE(package) << error;
    if (!package) {
        return;
    }
    auto executor = CreateInitializedPlugin(*package, error);
    ASSERT_NE(executor, nullptr) << error;
    const EnabledOperation operation{
        executor->Contract().operations.front(), package->maxPayloadSize, package->maxResultSize
    };
    ExecutionRuntime runtime(std::move(executor), ComputeOptions());

    const auto result = Execute(runtime, operation, R"({"value":42})");
    EXPECT_EQ(result.Code(), execution_contract::ExecutionCode::kInvalidArgument);
    EXPECT_EQ(result.message, "输入载荷超过 Runtime 限制");
    EXPECT_EQ(runtime.Snapshot().rejectedInputs, 1U);
    EXPECT_TRUE(Execute(runtime, operation, "{}").IsSucceeded());
}

TEST_F(ModelPluginTest, ExecuteRejectsOversizedResult)
{
    WriteModelInfo("SolveLargeStringRef", "string_ref", true, 16 * 1024 * 1024, 32);
    std::string error;
    auto executor = LoadPlugin(m_modelDir, error);
    ASSERT_NE(executor, nullptr) << error;

    const auto result = Execute(*executor, "{}");
    EXPECT_FALSE(result.IsSucceeded());
    EXPECT_EQ(result.message, "模型结果超过大小限制");
}

TEST_F(ModelPluginTest, ExecuteReturnsAlgorithmError)
{
    WriteModelInfo("SolveErrorStringRef");
    std::string error;
    auto executor = LoadPlugin(m_modelDir, error);
    ASSERT_NE(executor, nullptr) << error;

    const auto result = Execute(*executor, "{}");
    EXPECT_FALSE(result.IsSucceeded());
    EXPECT_EQ(result.message, "返回值 17");
    EXPECT_EQ(std::get<ExecutionFailure>(result.value).externalCode, 17);
    EXPECT_FALSE(result.IsSucceeded());
}

TEST_F(ModelPluginTest, ExecuteContainsAlgorithmException)
{
    WriteModelInfo("SolveThrowingStringRef");
    std::string error;
    auto executor = LoadPlugin(m_modelDir, error);
    ASSERT_NE(executor, nullptr) << error;

    const auto result = Execute(*executor, "{}");
    EXPECT_FALSE(result.IsSucceeded());
    EXPECT_EQ(result.message, "模型执行异常");
}

TEST_F(ModelPluginTest, ExceptionDiagnosticsPreserveBytesAtAndBeyondLimit)
{
    WriteModelInfo("SolveThrowingInputStringRef");
    std::string error;
    auto executor = LoadPlugin(m_modelDir, error);
    ASSERT_NE(executor, nullptr) << error;
    for (const auto size : std::array<std::size_t, 5>{2, 4095, 4096, 4097, 1024 * 1024}) {
        SCOPED_TRACE(size);
        auto input = "\"" + std::string(size - 2, 'x') + "\"";
        const auto expected = input.substr(0, 4096);
        const auto result = Execute(*executor, std::move(input));
        EXPECT_EQ(result.Code(), execution_contract::ExecutionCode::kExecutionFailed);
        EXPECT_EQ(result.message, "模型执行异常");
        const auto* failure = std::get_if<ExecutionFailure>(&result.value);
        if (!failure) {
            FAIL() << "外部异常没有转换为失败结果";
        }
        EXPECT_EQ(failure->diagnostics, expected);
    }
}

TEST_F(ModelPluginTest, OversizedOutputLogsActualReturnCodeWithoutChangingFailure)
{
    std::ostringstream output;
    const auto previous = spdlog::default_logger();
    const auto restore = test::ScopeExit([previous] { spdlog::set_default_logger(previous); });
    auto logger = std::make_shared<spdlog::logger>(
        "model-oversize-test", std::make_shared<spdlog::sinks::ostream_sink_mt>(output)
    );
    logger->set_pattern("%v");
    logger->set_level(spdlog::level::info);
    spdlog::set_default_logger(logger);
    for (const bool cstr : {false, true}) {
        SCOPED_TRACE(cstr);
        output.str({});
        output.clear();
        const auto function = cstr ? "SolveNonzeroSuccessCstr" : "SolveNonzeroSuccessStringRef";
        const auto signature = cstr ? "cstr" : "string_ref";
        WriteModelInfo(function, signature);
        std::string error;
        auto package = ModelPackage::Read(m_modelDir, error);
        if (!package) {
            FAIL() << error;
        }
        package->successCode = 200;
        package->maxResultSize = 1;
        auto executor = CreateInitializedPlugin(*package, error);
        ASSERT_NE(executor, nullptr) << error;
        const auto result = Execute(*executor, "{}");
        EXPECT_EQ(result.Code(), execution_contract::ExecutionCode::kExecutionFailed);
        EXPECT_EQ(result.message, "模型结果超过大小限制");
        const auto* failure = std::get_if<ExecutionFailure>(&result.value);
        if (!failure) {
            FAIL() << "超限输出没有转换为失败结果";
        }
        EXPECT_FALSE(failure->externalCode);
        EXPECT_TRUE(failure->diagnostics.empty());
        logger->flush();
        const auto logs = output.str();
        EXPECT_NE(logs.find("return_code=200"), std::string::npos);
        EXPECT_NE(logs.find("success_code=200"), std::string::npos);
        EXPECT_NE(logs.find("limit_bytes=1"), std::string::npos);
        const auto length = cstr ? "result_bytes_at_least=2" : "result_bytes=11";
        EXPECT_NE(logs.find(length), std::string::npos);
    }
}

TEST_F(ModelPluginTest, RuntimeRejectsUnsupportedOperationBeforeActualModelPlugin)
{
    WriteModelInfo();
    std::string error;
    const auto package = ModelPackage::Read(m_modelDir, error);
    ASSERT_TRUE(package) << error;
    if (!package) {
        return;
    }
    auto executor = CreateInitializedPlugin(*package, error);
    ASSERT_NE(executor, nullptr) << error;
    PluginRuntimeOptions options;
    options.shutdown = std::make_shared<PluginShutdown>();
    options.configuration.instanceId = test::kTestInstanceId;
    auto& execution = options.configuration.execution;
    execution.operations = {{executor->Contract().operations.front(), package->maxPayloadSize, package->maxResultSize}};
    execution.maxActiveExecutions = 1;
    execution.maxLiveSessions = 1;
    execution.maxQueuedTasks = 0;
    execution.maxQueuedInputBytes = 0;
    execution.maxRetainedInputBytes = package->maxPayloadSize;
    execution.maxCallInputBytes = package->maxPayloadSize;
    execution.executionTimeout = std::chrono::milliseconds(0);
    options.authorize = [](const auto&, auto&) { return std::optional<execution_contract::ExecutionOutcome>{}; };
    const auto release = executor->Contract().release;
    PluginRuntime runtime(std::move(executor), options);
    execution_contract::ExecutionAssignment metadata;
    metadata.selection = {release, "acoustic.tl.section"};
    metadata.binding = {"task", "task", "control", "node", options.configuration.instanceId};
    metadata.requestId = "unsupported-operation";
    metadata.selectedOutputEncoding = PayloadEncoding::kJson;
    const auto prepared =
        runtime.PrepareTask(std::move(metadata), 2, std::chrono::steady_clock::now() + std::chrono::seconds(2));
    ASSERT_TRUE(std::holds_alternative<TaskOutcome>(prepared));
    const auto& rejected = std::get<TaskOutcome>(prepared);
    EXPECT_EQ(rejected.Code(), execution_contract::ExecutionCode::kInvalidArgument);
    EXPECT_TRUE(rejected.WasNotStarted());
    EXPECT_EQ(runtime.Snapshot().execution.running, 0U);
    runtime.RequestStop();
    EXPECT_TRUE(runtime.WaitStopped());
}

TEST_F(ModelPluginTest, RejectsExpiredAndStoppedCallsBeforeInvokingAlgorithm)
{
    WriteModelInfo();
    std::string error;
    auto executor = LoadPlugin(m_modelDir, error);
    ASSERT_NE(executor, nullptr) << error;
    auto request = test::MakePluginRequest("{}");
    PluginExecutionContext context;
    context.deadline = std::chrono::steady_clock::now() - std::chrono::seconds(1);
    EXPECT_EQ(executor->Execute(request, context).Code(), execution_contract::ExecutionCode::kTimeout);
    context.deadline = std::chrono::steady_clock::time_point::max();
    context.stopRequested = [] { return true; };
    EXPECT_EQ(executor->Execute(request, context).Code(), execution_contract::ExecutionCode::kUnavailable);
}

TEST_F(ModelPluginTest, ValidatesJsonInModelBoundary)
{
    WriteModelInfo();
    std::string error;
    auto executor = LoadPlugin(m_modelDir, error);
    ASSERT_NE(executor, nullptr) << error;
    for (const auto* payload : {"", "   ", "invalid", "{\"a\":}", "{}extra", "{}{}", "[1,]"}) {
        EXPECT_EQ(Execute(*executor, payload).Code(), execution_contract::ExecutionCode::kInvalidArgument) << payload;
    }
}

TEST_F(ModelPluginTest, AcceptsAnyValidJsonInputAndSuccessfulOutput)
{
    WriteModelInfo("SolvePassthroughStringRef");
    std::string error;
    auto executor = LoadPlugin(m_modelDir, error);
    ASSERT_NE(executor, nullptr) << error;
    for (const auto* payload : {"{}", "[]", "[1,2,3]", "42", "\"str\"", "true", "false", "null", "  [1]\r\n"}) {
        const auto result = Execute(*executor, payload);
        ASSERT_TRUE(result.IsSucceeded()) << payload << ": " << result.message;
        EXPECT_EQ(std::get<ExecutionSuccess>(result.value).result, payload);
    }
}

TEST_F(ModelPluginTest, RejectsAlgorithmSuccessContainingNonJsonOutput)
{
    WriteModelInfo("SolveLargeStringRef");
    std::string error;
    auto executor = LoadPlugin(m_modelDir, error);
    ASSERT_NE(executor, nullptr) << error;
    const auto result = Execute(*executor, "{}");
    EXPECT_EQ(result.Code(), execution_contract::ExecutionCode::kExecutionFailed);
    EXPECT_FALSE(result.IsSucceeded());
    EXPECT_NE(result.message.find("合法 JSON"), std::string::npos);
}

TEST_F(ModelPluginTest, BothAbisExtractErrorMessageAndKeepFunctionReturnCode)
{
    for (const auto& abi : {"string_ref", "cstr"}) {
        const auto function = std::string(abi) == "cstr" ? "SolveDetailedErrorCstr" : "SolveDetailedErrorStringRef";
        WriteModelInfo(function, abi);
        std::string error;
        auto executor = LoadPlugin(m_modelDir, error);
        ASSERT_NE(executor, nullptr) << error;
        const auto input = R"({"error_code":999,"error_message":"水深必须大于零"})";
        const auto result = Execute(*executor, input);
        EXPECT_EQ(result.Code(), execution_contract::ExecutionCode::kExecutionFailed);
        EXPECT_EQ(result.message, "返回值 17, 错误码 999, 错误信息: 水深必须大于零");
        EXPECT_EQ(std::get<ExecutionFailure>(result.value).externalCode, 17);
        EXPECT_EQ(std::get<ExecutionFailure>(result.value).diagnostics, input);
        for (const auto& [diagnostic, expected] :
             {std::pair{R"({"error_code":0,"error_message":"参数错误"})", "返回值 17, 错误码 0, 错误信息: 参数错误"},
              std::pair{R"({"error_code":-3})", "返回值 17, 错误码 -3"},
              std::pair{R"({"error_message":"参数错误"})", "返回值 17, 错误信息: 参数错误"},
              std::pair{R"({"error_code":{},"error_message":"参数错误"})", "返回值 17, 错误信息: 参数错误"}}) {
            const auto partial = Execute(*executor, diagnostic);
            EXPECT_EQ(partial.message, expected);
            EXPECT_EQ(std::get<ExecutionFailure>(partial.value).externalCode, 17);
        }
        for (const auto* diagnostic : {"{}", "[]", "null", R"({"error_message":17})", R"({"error_message":""})"}) {
            const auto fallback = Execute(*executor, diagnostic);
            EXPECT_EQ(fallback.message, "返回值 17");
        }
    }
}

}  // namespace
}  // namespace dcp::plugin
