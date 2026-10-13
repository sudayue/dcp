#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <sstream>
#include <string>
#include <thread>
#include <variant>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include <spdlog/sinks/ostream_sink.h>
#include <spdlog/spdlog.h>

#include "acoustic_plugin/AcousticPlugin.h"
#include "application/AcousticConfiguration.h"
#include "execution/BellhopSolver.h"
#include "execution/PreparedFieldExecutor.h"
#include "plugins/framework/application/PluginHostApp.h"
#include "plugins/framework/application/PluginProcessOptions.h"
#include "prepared_field/FieldWireFormat.h"

namespace dcp::plugin {
namespace {
using execution_contract::ExecutionCode;

AcousticConfiguration TestConfiguration()
{
    AcousticConfiguration configuration;
    configuration.snapshotEnabled = false;
    return configuration;
}

nlohmann::json ReadFixture()
{
    std::ifstream stream(std::filesystem::path(DCP_PREPARED_FIELD_FIXTURE_DIRECTORY) / "Request.json");
    if (!stream) {
        throw std::runtime_error("无法读取已准备断面测试夹具");
    }
    return nlohmann::json::parse(stream);
}

ExecutionRequest MakeRequest(std::string body)
{
    return {
        "prepared-test", std::string(acoustic_plugin::kSolvePreparedFieldOperation), PayloadEncoding::kJson,
        std::move(body)
    };
}

TEST(PreparedFieldPluginTest, PublishesOnePublicBinaryCompute)
{
    const auto descriptor = AcousticDescriptor(std::string(64, 'a'));
    ASSERT_FALSE(descriptor.Validate());
    ASSERT_EQ(descriptor.operations.size(), 1);
    const auto& operation = descriptor.operations.front();
    EXPECT_EQ(operation.name, "solve_prepared_field");
    EXPECT_EQ(operation.kind, PluginOperationKind::kCompute);
    EXPECT_EQ(operation.visibility, PluginOperationVisibility::kPublic);
    EXPECT_EQ(operation.inputEncoding, PayloadEncoding::kJson);
    EXPECT_EQ(operation.outputEncoding, PayloadEncoding::kBinary);
    EXPECT_EQ(descriptor.limits.maxRunning, 1);
    EXPECT_EQ(descriptor.limits.maxInputSize, 60U * 1024 * 1024);
    EXPECT_EQ(descriptor.limits.maxResultSize, 32U * 1024 * 1024);
}

TEST(PreparedFieldPluginTest, RejectsWrongContractMalformedAndUnsupportedMode)
{
    PreparedFieldExecutor executor(TestConfiguration());
    PluginExecutionContext context;
    auto wrong = MakeRequest("{}");
    wrong.operation = "calculate";
    EXPECT_EQ(executor.Execute(wrong, context).Code(), ExecutionCode::kInvalidArgument);
    wrong = MakeRequest("{}");
    wrong.inputEncoding = PayloadEncoding::kProtobuf;
    EXPECT_EQ(executor.Execute(wrong, context).Code(), ExecutionCode::kInvalidArgument);
    EXPECT_EQ(executor.Execute(MakeRequest("{"), context).Code(), ExecutionCode::kInvalidArgument);
    EXPECT_EQ(executor.Execute(MakeRequest("[]"), context).Code(), ExecutionCode::kInvalidArgument);
    auto input = ReadFixture();
    input["RunType"] = "Ray";
    EXPECT_EQ(executor.Execute(MakeRequest(input.dump()), context).Code(), ExecutionCode::kInvalidArgument);
    input = ReadFixture();
    input["ModelCode"] = 19;
    EXPECT_EQ(executor.Execute(MakeRequest(input.dump()), context).Code(), ExecutionCode::kInvalidArgument);
    EXPECT_TRUE(executor.Drain(std::chrono::steady_clock::now() + std::chrono::seconds(1)));
}

TEST(PreparedFieldPluginTest, EnforcesGridResultWorkAndDomLimits)
{
    PluginExecutionContext context;
    PreparedFieldExecutor executor(TestConfiguration());
    auto input = ReadFixture();
    input["RecvDepth"] = {{"Start", 1}, {"End", 2000}, {"NRz", 2001}};
    input["RecvRange"] = {{"Start", 1}, {"End", 2000}, {"NRr", 2000}};
    EXPECT_EQ(executor.Execute(MakeRequest(input.dump()), context).Code(), ExecutionCode::kUnavailable);
    input = ReadFixture();
    context.maxResultSize = 32;
    EXPECT_EQ(executor.Execute(MakeRequest(input.dump()), context).Code(), ExecutionCode::kUnavailable);

    auto constrained = TestConfiguration();
    constrained.maxWorkBytes = 1024;
    PreparedFieldExecutor small(constrained);
    auto body = MakeRequest("{\"Extra\":[" + std::string(500, ' ') + "0,0,0,0,0,0,0,0]}");
    const auto rejectedDom = small.Execute(body, context);
    EXPECT_EQ(rejectedDom.Code(), ExecutionCode::kUnavailable);
    EXPECT_NE(rejectedDom.message.find("DOM"), std::string::npos);
    constrained.maxWorkBytes = 1;
    PreparedFieldExecutor noCapacity(constrained);
    EXPECT_EQ(noCapacity.Execute(MakeRequest("{}"), context).Code(), ExecutionCode::kUnavailable);
}

TEST(PreparedFieldPluginTest, StopsBeforeParsingAndDistinguishesDeadline)
{
    PreparedFieldExecutor executor(TestConfiguration());
    PluginExecutionContext context;
    context.stopRequested = [] { return true; };
    EXPECT_EQ(executor.Execute(MakeRequest("{"), context).Code(), ExecutionCode::kCancelled);
    context.deadline = std::chrono::steady_clock::now();
    EXPECT_EQ(executor.Execute(MakeRequest("{"), context).Code(), ExecutionCode::kTimeout);
}

TEST(PreparedFieldPluginTest, BinaryResultEqualsDirectSolverAcrossReusedPool)
{
    auto configuration = TestConfiguration();
    configuration.solverThreads = 2;
    PreparedFieldExecutor executor(configuration);
    BellhopSolver direct(2);
    PluginExecutionContext context;
    context.allowedThreads = 2;
    auto input = ReadFixture();
    input["NumThreads"] = 1;
    for (const auto* mode : {"Coherent", "Incoherent", "SemiCoherent"}) {
        input["RunType"] = mode;
        const auto expected = direct.Solve(input, context, configuration.maxWorkBytes);
        auto outcome = executor.Execute(MakeRequest(input.dump()), context);
        ASSERT_TRUE(outcome.IsSucceeded()) << outcome.message;
        const auto encoded = std::move(outcome).TakeResultData();
        const auto decoded = prepared_field::FieldWireFormat::Decode(encoded);
        ASSERT_TRUE(std::holds_alternative<prepared_field::FastAcousticResult>(decoded));
        const auto& actual = std::get<prepared_field::FastAcousticResult>(decoded);
        EXPECT_EQ(actual.NRz, expected.NRz);
        EXPECT_EQ(actual.NRr, expected.NRr);
        EXPECT_EQ(actual.NumThreads, 1);
        EXPECT_EQ(actual.TLout, expected.TLout);
    }
    EXPECT_TRUE(executor.Drain(std::chrono::steady_clock::now() + std::chrono::seconds(1)));
    EXPECT_TRUE(executor.Drain(std::chrono::steady_clock::now() + std::chrono::seconds(1)));
    EXPECT_TRUE(direct.Drain(std::chrono::steady_clock::now() + std::chrono::seconds(1)));
}

TEST(PreparedFieldPluginTest, LogsMonotonicStagesAndRequestIdentity)
{
    std::ostringstream captured;
    auto sink = std::make_shared<spdlog::sinks::ostream_sink_mt>(captured);
    auto logger = std::make_shared<spdlog::logger>("prepared-field-test", sink);
    const auto previous = spdlog::default_logger();
    spdlog::set_default_logger(logger);
    {
        PreparedFieldExecutor executor(TestConfiguration());
        PluginExecutionContext context;
        context.taskId = "task-prepared";
        context.rootTaskId = "root-prepared";
        const auto outcome = executor.Execute(MakeRequest("{"), context);
        EXPECT_EQ(outcome.Code(), ExecutionCode::kInvalidArgument);
    }
    spdlog::set_default_logger(previous);
    const auto text = captured.str();
    EXPECT_NE(text.find("request_id=prepared-test"), std::string::npos);
    EXPECT_NE(text.find("task_id=task-prepared"), std::string::npos);
    for (const auto* field :
         {"input_parse_ms=", "solve_ms=", "result_encode_ms=", "total_ms=", "input_bytes=", "result_bytes=",
          "requested_threads=", "actual_threads="}) {
        EXPECT_NE(text.find(field), std::string::npos);
    }
}

TEST(PreparedFieldPluginTest, FactoryOwnsResourcesAndRejectsRemovedOptions)
{
    PluginProcessOptions options;
    options.maxRunning = 2;
    EXPECT_THROW(ValidateAcousticConfiguration(options, {}), std::invalid_argument);
    options.maxRunning = 1;
    options.enabledOperations = {"calculate"};
    EXPECT_THROW(ValidateAcousticConfiguration(options, {}), std::invalid_argument);
    options.enabledOperations = {"solve_prepared_field"};
    options.allowedThreads = 9;
    EXPECT_THROW(ValidateAcousticConfiguration(options, {}), std::invalid_argument);
    options.allowedThreads = 1;
    auto loaded = CreateAcousticPlugin(AcousticDescriptor(std::string(64, 'b')), options, {});
    EXPECT_FALSE(loaded.workflow);
    ASSERT_TRUE(loaded.drainOwnedResources);
    EXPECT_TRUE(loaded.drainOwnedResources(std::chrono::steady_clock::now() + std::chrono::seconds(1)));
}

}  // namespace
}  // namespace dcp::plugin
