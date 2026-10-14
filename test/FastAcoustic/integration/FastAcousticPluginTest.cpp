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

#include "FastAcoustic.h"
#include "FastAcousticPlugin/FastAcousticPlugin.h"
#include "ThreadPool.h"
#include "application/FastAcousticConfiguration.h"
#include "execution/FastAcousticExecutor.h"
#include "execution/FastAcousticResult.h"
#include "infra/config/YamlReader.h"
#include "plugins/framework/application/PluginHostApp.h"
#include "plugins/framework/application/PluginProcessOptions.h"

namespace dcp::plugin {
namespace {
using execution_contract::ExecutionCode;

FastAcousticConfiguration TestConfiguration()
{
    FastAcousticConfiguration configuration;
    configuration.snapshots.enabled = false;
    return configuration;
}

nlohmann::json ReadFixture()
{
    std::ifstream stream(std::filesystem::path(DCP_FAST_ACOUSTIC_FIXTURE_DIRECTORY) / "Request.json");
    if (!stream) {
        throw std::runtime_error("无法读取已准备断面测试夹具");
    }
    return nlohmann::json::parse(stream);
}

ExecutionRequest MakeRequest(std::string body)
{
    return {
        "prepared-test", std::string(fast_acoustic_plugin::kFastAcousticOperation), PayloadEncoding::kJson,
        std::move(body)
    };
}

TEST(FastAcousticPluginTest, PublishesOnePublicBinaryCompute)
{
    const auto descriptor = FastAcousticDescriptor(std::string(64, 'a'));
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

TEST(FastAcousticPluginTest, RejectsWrongContractMalformedAndUnsupportedMode)
{
    FastAcousticExecutor executor(TestConfiguration());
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

TEST(FastAcousticPluginTest, EnforcesGridResultWorkAndDomLimits)
{
    PluginExecutionContext context;
    FastAcousticExecutor executor(TestConfiguration());
    auto input = ReadFixture();
    input["RecvDepth"] = {{"Start", 1}, {"End", 2000}, {"NRz", 2001}};
    input["RecvRange"] = {{"Start", 1}, {"End", 2000}, {"NRr", 2000}};
    EXPECT_EQ(executor.Execute(MakeRequest(input.dump()), context).Code(), ExecutionCode::kUnavailable);
    input = ReadFixture();
    context.maxResultSize = 32;
    EXPECT_EQ(executor.Execute(MakeRequest(input.dump()), context).Code(), ExecutionCode::kUnavailable);

    auto constrained = TestConfiguration();
    constrained.maxWorkBytes = 1024;
    FastAcousticExecutor small(constrained);
    auto body = MakeRequest("{\"Extra\":[" + std::string(500, ' ') + "0,0,0,0,0,0,0,0]}");
    const auto rejectedDom = small.Execute(body, context);
    EXPECT_EQ(rejectedDom.Code(), ExecutionCode::kUnavailable);
    EXPECT_NE(rejectedDom.message.find("DOM"), std::string::npos);
    constrained.maxWorkBytes = 1;
    FastAcousticExecutor noCapacity(constrained);
    EXPECT_EQ(noCapacity.Execute(MakeRequest("{}"), context).Code(), ExecutionCode::kUnavailable);
}

TEST(FastAcousticPluginTest, StopsBeforeParsingAndDistinguishesDeadline)
{
    FastAcousticExecutor executor(TestConfiguration());
    PluginExecutionContext context;
    context.stopRequested = [] { return true; };
    EXPECT_EQ(executor.Execute(MakeRequest("{"), context).Code(), ExecutionCode::kCancelled);
    context.deadline = std::chrono::steady_clock::now();
    EXPECT_EQ(executor.Execute(MakeRequest("{"), context).Code(), ExecutionCode::kTimeout);
}

TEST(FastAcousticPluginTest, BinaryResultEqualsDirectSolverAcrossReusedPool)
{
    auto configuration = TestConfiguration();
    configuration.solverThreads = 2;
    FastAcousticExecutor executor(configuration);
    ThreadPool directPool(2);
    FastAcousticControl control;
    control.maxWorkBytes = configuration.maxWorkBytes;
    PluginExecutionContext context;
    context.allowedThreads = 2;
    auto input = ReadFixture();
    input["NumThreads"] = 1;
    for (const auto* mode : {"Coherent", "Incoherent", "SemiCoherent"}) {
        input["RunType"] = mode;
        const auto expected = FastAcousticLocal(input, directPool, control);
        auto outcome = executor.Execute(MakeRequest(input.dump()), context);
        ASSERT_TRUE(outcome.IsSucceeded()) << outcome.message;
        const auto encoded = std::move(outcome).TakeResultData();
        const fast_acoustic::FastAcousticResult expectedField{
            expected.NRz, expected.NRr, expected.NumThreads, expected.TLout
        };
        const auto expectedBytes = fast_acoustic::EncodeFastAcousticResult(expectedField);
        ASSERT_TRUE(std::holds_alternative<std::string>(expectedBytes));
        EXPECT_EQ(expected.NumThreads, 1);
        EXPECT_EQ(encoded, std::get<std::string>(expectedBytes));
    }
    EXPECT_TRUE(executor.Drain(std::chrono::steady_clock::now() + std::chrono::seconds(1)));
    EXPECT_TRUE(executor.Drain(std::chrono::steady_clock::now() + std::chrono::seconds(1)));
    EXPECT_TRUE(directPool.CloseAndDrainUntil(std::chrono::steady_clock::now() + std::chrono::seconds(1)));
}

TEST(FastAcousticPluginTest, LogsMonotonicStagesAndRequestIdentity)
{
    std::ostringstream captured;
    auto sink = std::make_shared<spdlog::sinks::ostream_sink_mt>(captured);
    auto logger = std::make_shared<spdlog::logger>("prepared-field-test", sink);
    const auto previous = spdlog::default_logger();
    spdlog::set_default_logger(logger);
    {
        FastAcousticExecutor executor(TestConfiguration());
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

TEST(FastAcousticPluginTest, FactoryOwnsResourcesAndRejectsRemovedOptions)
{
    PluginProcessOptions options;
    options.maxRunning = 2;
    EXPECT_THROW(ReadFastAcousticConfiguration(options, {}), std::invalid_argument);
    options.maxRunning.reset();
    options.enabledOperations = {"calculate"};
    EXPECT_THROW(ReadFastAcousticConfiguration(options, {}), std::invalid_argument);
    options.enabledOperations.clear();
    options.allowedThreads = 9;
    EXPECT_THROW(ReadFastAcousticConfiguration(options, {}), std::invalid_argument);
    options.allowedThreads = 1;
    auto loaded = CreateFastAcousticPlugin(FastAcousticDescriptor(std::string(64, 'b')), options, {});
    EXPECT_FALSE(loaded.workflow);
    ASSERT_TRUE(loaded.drainOwnedResources);
    EXPECT_TRUE(loaded.drainOwnedResources(std::chrono::steady_clock::now() + std::chrono::seconds(1)));
}

class FastAcousticConfigurationTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_path = std::filesystem::temp_directory_path() /
                 ("dcp-fast-acoustic-config-" +
                  std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".yaml");
    }
    void TearDown() override { std::filesystem::remove(m_path); }
    void Write(const std::string& content)
    {
        std::ofstream stream(m_path);
        stream << content;
        stream.close();
    }
    std::filesystem::path m_path;
};

TEST_F(FastAcousticConfigurationTest, ReadsDeploymentFieldsAndKeepsFixedPolicies)
{
    Write(
        "instance_name: node01\nlisten_endpoint: 127.0.0.1:8730\nadvertise_endpoint: 127.0.0.1:8730\n"
        "platform_endpoint: 127.0.0.1:8720\nplugin_db: db/plugin.db\nlog_file: acoustic.log\n"
        "solver_threads: 4\npayload_directory: payload\nsnapshot_directory: snapshots/node01\n"
    );
    const auto options = ReadPluginProcessOptions(YamlReader(m_path));
    const auto configuration = ReadFastAcousticConfiguration(options, m_path);
    EXPECT_EQ(configuration.solverThreads, 4U);
    EXPECT_EQ(configuration.maxWorkBytes, 256U * 1024 * 1024);
    EXPECT_EQ(configuration.snapshots.directory, "snapshots/node01");
    EXPECT_TRUE(configuration.snapshots.enabled);
    EXPECT_EQ(configuration.snapshots.queueBytes, 64U * 1024 * 1024);
    EXPECT_EQ(configuration.snapshots.diskBytes, 1024U * 1024 * 1024);
    EXPECT_EQ(configuration.snapshots.retention, std::chrono::hours(1));
    EXPECT_FALSE(options.maxRunning);
    EXPECT_TRUE(options.enabledOperations.empty());
    EXPECT_EQ(options.executionTimeout, std::chrono::seconds(120));
    EXPECT_EQ(options.shutdownTimeout, std::chrono::seconds(5));
    EXPECT_EQ(options.payloadDirectory, "payload");
}

TEST_F(FastAcousticConfigurationTest, RejectsFixedPolicyKeysTyposAndRetiredConfiguration)
{
    const PluginProcessOptions options;
    for (const auto* key :
         {"enabled_operations",
          "max_running",
          "max_queued",
          "max_queued_size",
          "max_input_size",
          "max_result_size",
          "rpc_threads",
          "max_live_sessions",
          "max_retained_input_size",
          "max_call_input_size",
          "max_call_window",
          "max_payload_cache_size",
          "solver_work_size",
          "heartbeat_interval",
          "registration_retry_backoff",
          "registration_timeout",
          "execution_timeout",
          "shutdown_timeout",
          "snapshot",
          "datasets",
          "case_timeout",
          "calculation_result_memory_size",
          "solver_thread"}) {
        SCOPED_TRACE(key);
        Write(std::string(key) + ": null\n");
        EXPECT_THROW(ReadFastAcousticConfiguration(options, m_path), std::invalid_argument);
    }
    Write("snapshot_directory: ''\n");
    EXPECT_THROW(ReadFastAcousticConfiguration(options, m_path), std::invalid_argument);
    Write("{}\n");
    auto first = options;
    first.instanceName = "node01";
    first.listenEndpoint = "127.0.0.1:8730";
    auto second = first;
    second.listenEndpoint = "127.0.0.1:8731";
    EXPECT_NE(
        ReadFastAcousticConfiguration(first, m_path).snapshots.directory,
        ReadFastAcousticConfiguration(second, m_path).snapshots.directory
    );
}

}  // namespace
}  // namespace dcp::plugin
