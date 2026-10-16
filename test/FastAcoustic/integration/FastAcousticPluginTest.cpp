#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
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

double ReadFieldValue(std::string_view bytes, std::size_t offset)
{
    std::uint64_t bits = 0;
    for (std::size_t index = 0; index < sizeof(bits); ++index) {
        bits |= static_cast<std::uint64_t>(static_cast<unsigned char>(bytes[offset + index])) << (index * 8);
    }
    double value;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

TEST(FastAcousticPluginTest, PublishesOnePublicBinaryCompute)
{
    const auto descriptor = FastAcousticDescriptor(std::string(64, 'a'));
    ASSERT_FALSE(descriptor.Validate());
    ASSERT_EQ(descriptor.operations.size(), 1);
    const auto& operation = descriptor.operations.front();
    EXPECT_EQ(operation.name, "calculate");
    EXPECT_EQ(operation.kind, PluginOperationKind::kCompute);
    EXPECT_EQ(operation.visibility, PluginOperationVisibility::kPublic);
    EXPECT_EQ(operation.inputEncoding, PayloadEncoding::kJson);
    EXPECT_EQ(operation.outputEncoding, PayloadEncoding::kBinary);
    EXPECT_EQ(descriptor.limits.maxRunning, 1);
    EXPECT_EQ(descriptor.limits.maxInputSize, 60U * 1024 * 1024);
    EXPECT_EQ(descriptor.limits.maxResultSize, 32U * 1024 * 1024);
}

TEST(FastAcousticPluginTest, DistinguishesBuildsWithoutChangingProjectVersion)
{
    const std::string firstDigest(64, 'a');
    const std::string secondDigest(64, 'b');
    const auto first = FastAcousticDescriptor(firstDigest);
    const auto repeated = FastAcousticDescriptor(firstDigest);
    const auto second = FastAcousticDescriptor(secondDigest);
    EXPECT_FALSE(first.Validate());
    EXPECT_FALSE(second.Validate());
    EXPECT_EQ(first.release.version, std::string(DCP_FAST_ACOUSTIC_PLUGIN_VERSION) + "+sha256." + firstDigest);
    EXPECT_EQ(first.release.version, repeated.release.version);
    EXPECT_NE(first.release.version, second.release.version);
    EXPECT_EQ(first.release.packageDigest, firstDigest);
    EXPECT_EQ(second.release.packageDigest, secondDigest);
    const auto identityOnly = FastAcousticDescriptor({});
    EXPECT_EQ(identityOnly.release.pluginId, first.release.pluginId);
    EXPECT_EQ(identityOnly.release.version, DCP_FAST_ACOUSTIC_PLUGIN_VERSION);
    EXPECT_TRUE(identityOnly.Validate());
}

TEST(FastAcousticPluginTest, RejectsWrongContractMalformedAndUnsupportedMode)
{
    FastAcousticExecutor executor(TestConfiguration());
    PluginExecutionContext context;
    auto wrong = MakeRequest("{}");
    wrong.operation = "unsupported";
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

TEST(FastAcousticPluginTest, BinaryResultMatchesSerialBytesAndParallelNumericsAcrossReusedPool)
{
    auto configuration = TestConfiguration();
    configuration.solverThreads = 2;
    auto loaded = CreateFastAcousticPlugin(FastAcousticDescriptor(std::string(64, 'a')), configuration);
    ASSERT_TRUE(loaded.executor);
    ThreadPool directPool(2);
    FastAcousticControl control;
    control.maxWorkBytes = configuration.maxWorkBytes;
    PluginExecutionContext context;
    auto input = ReadFixture();
    // 原核按调度顺序原子累加 float 声压；并行数值沿用核心回归的 1e-3 dB 容差。
    constexpr double kParallelToleranceDb = 1.0e-3;
    for (const auto threads : {1, 2}) {
        input["NumThreads"] = threads;
        context.allowedThreads = threads;
        for (const auto* mode : {"Coherent", "Incoherent", "SemiCoherent"}) {
            SCOPED_TRACE(std::string(mode) + ",threads=" + std::to_string(threads));
            input["RunType"] = mode;
            FastAcousticLocalResult expected;
            std::string message;
            ASSERT_EQ(FastAcousticLocal(input, directPool, control, expected, message), FastAcousticStatus::kSucceeded)
                << message;
            const fast_acoustic::FastAcousticResult expectedField{
                expected.NRz, expected.NRr, expected.NumThreads, expected.TLout
            };
            const auto expectedBytes = fast_acoustic::EncodeFastAcousticResult(expectedField);
            ASSERT_TRUE(std::holds_alternative<std::string>(expectedBytes));
            const auto& reference = std::get<std::string>(expectedBytes);
            EXPECT_EQ(expected.NumThreads, threads);
            for (int repeat = 0; repeat < 5; ++repeat) {
                SCOPED_TRACE(repeat);
                auto outcome = loaded.executor->Execute(MakeRequest(input.dump()), context);
                ASSERT_TRUE(outcome.IsSucceeded()) << outcome.message;
                const auto encoded = std::move(outcome).TakeResultData();
                ASSERT_EQ(encoded.size(), reference.size());
                ASSERT_EQ(
                    encoded.substr(0, fast_acoustic::kFieldHeaderSize),
                    reference.substr(0, fast_acoustic::kFieldHeaderSize)
                );
                if (threads == 1) {
                    EXPECT_EQ(encoded, reference);
                } else {
                    for (std::size_t index = 0; index < expected.TLout.size(); ++index) {
                        const auto value = ReadFieldValue(encoded, fast_acoustic::kFieldHeaderSize + index * 8);
                        EXPECT_TRUE(std::isfinite(value));
                        EXPECT_NEAR(value, expected.TLout[index], kParallelToleranceDb) << index;
                    }
                }
            }
        }
    }
    EXPECT_TRUE(loaded.drainOwnedResources(std::chrono::steady_clock::now() + std::chrono::seconds(1)));
    EXPECT_TRUE(loaded.drainOwnedResources(std::chrono::steady_clock::now() + std::chrono::seconds(1)));
    EXPECT_TRUE(directPool.CloseAndDrainUntil(std::chrono::steady_clock::now() + std::chrono::seconds(1)));
}

TEST(FastAcousticPluginTest, MapsSolverFailureValuesAndReusesPoolAfterWorkerCancellation)
{
    auto configuration = TestConfiguration();
    configuration.solverThreads = 2;
    FastAcousticExecutor executor(configuration);
    PluginExecutionContext context;
    context.allowedThreads = 2;
    auto input = ReadFixture();
    input["SSP"]["Dim1"]["C"] = {1500.0};
    EXPECT_EQ(executor.Execute(MakeRequest(input.dump()), context).Code(), ExecutionCode::kInvalidArgument);

    input = ReadFixture();
    input["NumThreads"] = 2;
    input["Angles"]["NumRays"] = 10000;
    std::atomic<int> checks{0};
    context.stopRequested = [&] { return checks.fetch_add(1) == 100; };
    EXPECT_EQ(executor.Execute(MakeRequest(input.dump()), context).Code(), ExecutionCode::kCancelled);
    EXPECT_GE(checks.load(), 101);
    context.stopRequested = {};
    EXPECT_TRUE(executor.Execute(MakeRequest(ReadFixture().dump()), context).IsSucceeded());
    EXPECT_TRUE(executor.Drain(std::chrono::steady_clock::now() + std::chrono::seconds(1)));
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

TEST(FastAcousticPluginTest, ConfigurationRejectsOverridesAndFactoryOwnsResources)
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
    auto loaded = CreateFastAcousticPlugin(
        FastAcousticDescriptor(std::string(64, 'b')), ReadFastAcousticConfiguration(options, {})
    );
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
    EXPECT_EQ(options.allowedThreads, 1U);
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

TEST_F(FastAcousticConfigurationTest, AssemblesYamlSolverBudgetIntoActualExecution)
{
    for (const auto threads : {1U, 2U}) {
        SCOPED_TRACE(threads);
        Write(
            "instance_name: node01\nlisten_endpoint: 127.0.0.1:8730\n"
            "advertise_endpoint: 127.0.0.1:8730\nsolver_threads: " +
            std::to_string(threads) + "\n"
        );
        auto options = ReadPluginProcessOptions(YamlReader(m_path));
        auto configuration = ReadFastAcousticConfiguration(options, m_path);
        options.allowedThreads = configuration.solverThreads;
        // 本测试只验证求解装配，避免额外发布诊断文件。
        configuration.snapshots.enabled = false;
        auto loaded = CreateFastAcousticPlugin(FastAcousticDescriptor(std::string(64, 'c')), std::move(configuration));
        ASSERT_TRUE(loaded.executor);
        PluginExecutionContext context;
        context.allowedThreads = options.allowedThreads;
        auto input = ReadFixture();
        input["NumThreads"] = 8;
        const auto outcome = loaded.executor->Execute(MakeRequest(input.dump()), context);
        ASSERT_TRUE(outcome.IsSucceeded()) << outcome.message;
        const auto& bytes = std::get<ExecutorSuccess>(outcome.value).result;
        ASSERT_GE(bytes.size(), fast_acoustic::kFieldHeaderSize);
        // BTL1 第 16 至 19 字节为实际求解线程数的小端 uint32。
        EXPECT_EQ(static_cast<unsigned char>(bytes[16]), threads);
        EXPECT_EQ(bytes.substr(17, 3), std::string(3, '\0'));
        EXPECT_TRUE(loaded.drainOwnedResources(std::chrono::steady_clock::now() + std::chrono::seconds(1)));
    }
    for (const auto* value : {"0", "9"}) {
        Write("solver_threads: " + std::string(value) + "\n");
        EXPECT_THROW(ReadFastAcousticConfiguration(PluginProcessOptions{}, m_path), std::invalid_argument);
    }
}

TEST_F(FastAcousticConfigurationTest, KeepsFixedPoliciesWhenUnusedYamlKeysArePresent)
{
    const PluginProcessOptions options;
    for (const auto* key :
         {"max_queued",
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
        const auto configuration = ReadFastAcousticConfiguration(options, m_path);
        EXPECT_EQ(configuration.solverThreads, options.allowedThreads);
        EXPECT_EQ(configuration.maxWorkBytes, 256U * 1024 * 1024);
        EXPECT_TRUE(configuration.snapshots.enabled);
        EXPECT_EQ(configuration.snapshots.queueBytes, 64U * 1024 * 1024);
        EXPECT_EQ(configuration.snapshots.diskBytes, 1024U * 1024 * 1024);
        EXPECT_EQ(configuration.snapshots.retention, std::chrono::hours(1));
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
