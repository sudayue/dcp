#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <future>
#include <iterator>
#include <limits>
#include <memory>
#include <optional>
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
#include "FastAcousticPlugin.h"
#include "ThreadPool.h"
#include "plugins/framework/application/PluginHostApp.h"
#include "plugins/framework/execution/PluginRuntime.h"
#include "support/ExecutionFixture.h"
#include "support/ScopeExit.h"

namespace dcp::fast_acoustic_plugin {
namespace {
using execution_contract::ExecutionCode;

using execution_contract::PayloadEncoding;
using plugin::ExecutionRequest;
using plugin::PluginExecutionContext;

constexpr std::size_t kFieldHeaderSize = 32;

class FastAcousticPluginTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_directory =
            std::filesystem::temp_directory_path() /
            ("dcp-acoustic-plugin-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        m_plugin = CreatePlugin(Descriptor(), Configuration{2, m_directory});
    }
    void TearDown() override
    {
        if (m_runtime) {
            m_runtime->RequestStop();
            test::RequireTestDrain(m_runtime->WaitStopped(), "声学正式运行时");
        }
        test::RequireTestDrain(
            m_plugin.drainOwnedResources(std::chrono::steady_clock::now() + std::chrono::seconds(5)),
            "声学执行器后台资源"
        );
        m_runtime.reset();
        m_plugin = {};
        std::filesystem::remove_all(m_directory);
    }
    void BuildRuntime()
    {
        plugin::ComputeRuntimeOptions compute;
        compute.instanceId = test::kTestInstanceId;
        const auto& definition = m_plugin.descriptor;
        compute.maxRunning = definition.limits.maxRunning;
        compute.maxQueued = definition.limits.maxQueued;
        compute.maxQueuedSize = definition.limits.maxQueuedSize;
        compute.maxPayloadSize = definition.limits.maxInputSize;
        compute.maxResultSize = definition.limits.maxResultSize;
        compute.allowedThreads = 2;
        compute.executionTimeout = std::chrono::milliseconds(0);
        plugin::PluginRuntimeOptions options;
        options.instanceId = compute.instanceId;
        options.advertisement.definition = definition;
        options.advertisement.capabilities = {
            {{"calculate", definition.limits.maxInputSize, definition.limits.maxResultSize}}, 64
        };
        ASSERT_FALSE(options.advertisement.Validate());
        options.executions = std::make_shared<plugin::ExecutionTracker>();
        options.admission = std::make_shared<plugin::RuntimeAdmission>(
            64, definition.limits.maxInputSize + definition.limits.maxQueuedSize
        );
        options.activity = std::make_shared<plugin::RuntimeActivity>(1);
        options.shutdown = compute.shutdown;
        options.authorize = [](const auto&, auto&) { return std::optional<execution_contract::ExecutionOutcome>{}; };
        compute.admission = options.admission;
        compute.activity = options.activity;
        compute.enabledOperations = options.advertisement.capabilities.enabledOperations;
        m_runtime = std::make_unique<plugin::PluginRuntime>(
            std::make_unique<plugin::ComputeRuntime>(std::move(m_plugin.executor), compute), nullptr, options
        );
    }
    execution_contract::ExecutionAssignment Metadata(std::string operation) const
    {
        execution_contract::ExecutionAssignment metadata;
        metadata.selection = {m_plugin.descriptor.release, std::move(operation)};
        metadata.binding = {
            "00000000-0000-4000-8000-000000000001", "00000000-0000-4000-8000-000000000001",
            "00000000-0000-4000-8000-000000000002", "00000000-0000-4000-8000-000000000003", test::kTestInstanceId
        };
        metadata.requestId = "formal-prepared-input";
        return metadata;
    }
    std::filesystem::path m_directory;
    plugin::LoadedPlugin m_plugin;
    std::unique_ptr<plugin::PluginRuntime> m_runtime;
};

std::uint64_t ReadUnsigned(std::string_view bytes, std::size_t offset, std::size_t width)
{
    std::uint64_t value = 0;
    for (std::size_t index = 0; index < width; ++index) {
        value |= static_cast<std::uint64_t>(static_cast<unsigned char>(bytes[offset + index])) << (index * 8);
    }
    return value;
}

void ExpectHeader(std::string_view bytes, const FastAcousticLocalResult& expected)
{
    ASSERT_EQ(bytes.size(), kFieldHeaderSize + expected.TLout.size() * 8);
    const std::array<unsigned char, 8> prefix{'B', 'T', 'L', '1', 1, 0, 32, 0};
    for (std::size_t index = 0; index < prefix.size(); ++index) {
        EXPECT_EQ(static_cast<unsigned char>(bytes[index]), prefix[index]);
    }
    EXPECT_EQ(ReadUnsigned(bytes, 8, 4), expected.NRz);
    EXPECT_EQ(ReadUnsigned(bytes, 12, 4), expected.NRr);
    EXPECT_EQ(ReadUnsigned(bytes, 16, 4), expected.NumThreads);
    EXPECT_EQ(ReadUnsigned(bytes, 20, 2), 1U);
    EXPECT_EQ(ReadUnsigned(bytes, 22, 2), 0U);
    EXPECT_EQ(ReadUnsigned(bytes, 24, 8), expected.TLout.size() * 8);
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
    return {"prepared-test", std::string("calculate"), std::move(body)};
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

TEST_F(FastAcousticPluginTest, PublishesOnePublicBinaryCompute)
{
    const auto descriptor = Descriptor();
    ASSERT_FALSE(descriptor.Validate());
    ASSERT_EQ(descriptor.operations.size(), 1);
    const auto& operation = descriptor.operations.front();
    EXPECT_EQ(operation.name, "calculate");
    EXPECT_EQ(operation.kind, PluginOperationKind::kCompute);
    EXPECT_EQ(operation.inputEncoding, PayloadEncoding::kJson);
    EXPECT_EQ(operation.outputEncoding, PayloadEncoding::kBinary);
    EXPECT_EQ(descriptor.limits.maxRunning, 1);
    EXPECT_EQ(descriptor.limits.maxInputSize, 60U * 1024 * 1024);
    EXPECT_EQ(descriptor.limits.maxResultSize, 32U * 1024 * 1024);
}

TEST_F(FastAcousticPluginTest, UsesProjectVersionAsReleaseVersion)
{
    const auto descriptor = Descriptor();
    EXPECT_FALSE(descriptor.Validate());
    EXPECT_EQ(descriptor.release.pluginId, "dcp.acoustic");
    EXPECT_EQ(descriptor.release.version, DCP_FAST_ACOUSTIC_PLUGIN_VERSION);
}

TEST_F(FastAcousticPluginTest, RejectsMalformedAndUnsupportedPhysicalMode)
{
    auto& executor = *m_plugin.executor;
    PluginExecutionContext context;
    EXPECT_EQ(executor.Execute(MakeRequest("{}"), context).Code(), ExecutionCode::kInvalidArgument);
    EXPECT_EQ(executor.Execute(MakeRequest("{"), context).Code(), ExecutionCode::kInvalidArgument);
    EXPECT_EQ(executor.Execute(MakeRequest("[]"), context).Code(), ExecutionCode::kInvalidArgument);
    auto input = ReadFixture();
    input["RunType"] = "Ray";
    EXPECT_EQ(executor.Execute(MakeRequest(input.dump()), context).Code(), ExecutionCode::kInvalidArgument);
    input = ReadFixture();
    input["ModelCode"] = 19;
    EXPECT_EQ(executor.Execute(MakeRequest(input.dump()), context).Code(), ExecutionCode::kInvalidArgument);
    EXPECT_TRUE(m_plugin.drainOwnedResources(std::chrono::steady_clock::now() + std::chrono::seconds(1)));
}

TEST_F(FastAcousticPluginTest, RuntimeOwnsOperationAndFixedInputCapacityChecks)
{
    BuildRuntime();
    ASSERT_TRUE(m_runtime);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    const auto wrong = m_runtime->PrepareTask(Metadata("unsupported"), 2, deadline);
    ASSERT_TRUE(std::holds_alternative<TaskOutcome>(wrong));
    EXPECT_EQ(std::get<TaskOutcome>(wrong).Code(), ExecutionCode::kInvalidArgument);
    EXPECT_TRUE(std::get<TaskOutcome>(wrong).WasNotStarted());
    const auto oversized =
        m_runtime->PrepareTask(Metadata("calculate"), m_plugin.descriptor.limits.maxInputSize + 1, deadline);
    ASSERT_TRUE(std::holds_alternative<TaskOutcome>(oversized));
    EXPECT_EQ(std::get<TaskOutcome>(oversized).Code(), ExecutionCode::kUnavailable);
    EXPECT_TRUE(std::get<TaskOutcome>(oversized).WasNotStarted());
    EXPECT_EQ(m_runtime->Snapshot().compute.running, 0U);

    const auto body = ReadFixture().dump();
    auto prepared = m_runtime->PrepareTask(Metadata("calculate"), body.size(), deadline);
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<plugin::PluginRuntime::Task>>(prepared));
    auto completed = std::make_shared<std::promise<TaskOutcome>>();
    auto result = completed->get_future();
    std::get<std::shared_ptr<plugin::PluginRuntime::Task>>(prepared)->Execute(
        payload::Payload(body), [completed](TaskOutcome outcome) { completed->set_value(std::move(outcome)); }
    );
    ASSERT_EQ(result.wait_for(std::chrono::seconds(5)), std::future_status::ready);
    const auto outcome = result.get();
    ASSERT_TRUE(outcome.IsSucceeded()) << outcome.message;
    EXPECT_EQ(std::get<TaskSuccess>(outcome.value).resultEncoding, PayloadEncoding::kBinary);
}

TEST_F(FastAcousticPluginTest, MissingRunTypeUsesCoherentWithoutChangingRequestBody)
{
    PluginExecutionContext context;
    auto input = ReadFixture();
    auto explicitResult = m_plugin.executor->Execute(MakeRequest(input.dump()), context);
    ASSERT_TRUE(explicitResult.IsSucceeded()) << explicitResult.message;
    input.erase("RunType");
    const auto request = MakeRequest(input.dump());
    const auto originalBody = request.inputData;
    auto implicitResult = m_plugin.executor->Execute(request, context);
    ASSERT_TRUE(implicitResult.IsSucceeded()) << implicitResult.message;
    EXPECT_EQ(std::move(implicitResult).TakeResultData(), std::move(explicitResult).TakeResultData());
    EXPECT_EQ(request.inputData, originalBody);
}

TEST_F(FastAcousticPluginTest, RejectsSurfaceLongAndPreservesBottomLong)
{
    PluginExecutionContext context;
    auto input = ReadFixture();
    auto reference = m_plugin.executor->Execute(MakeRequest(input.dump()), context);
    ASSERT_TRUE(reference.IsSucceeded()) << reference.message;
    auto& bottom = input["Boudnary"]["Bottom"];
    bottom["InputType"] = "LinearLong";
    bottom["Geo"] = {
        {"AlphaR", {1800.0, 1800.0}},
        {"AlphaI", {0.5, 0.5}},
        {"BetaR", {0.0, 0.0}},
        {"BetaI", {0.0, 0.0}},
        {"Density", {1.8, 1.8}}
    };
    auto supported = m_plugin.executor->Execute(MakeRequest(input.dump()), context);
    ASSERT_TRUE(supported.IsSucceeded()) << supported.message;
    EXPECT_EQ(std::move(supported).TakeResultData(), std::move(reference).TakeResultData());
    auto surface = bottom;
    surface["halfspace"]["Depth"] = 0.0;
    surface["Shape"]["Depth"] = {0.0, 0.0};
    input["Boudnary"]["Surface"] = std::move(surface);
    const auto rejected = m_plugin.executor->Execute(MakeRequest(input.dump()), context);
    EXPECT_EQ(rejected.Code(), ExecutionCode::kInvalidArgument);
    EXPECT_NE(rejected.message.find("Surface"), std::string::npos);
}

TEST_F(FastAcousticPluginTest, EnforcesGridResultWorkAndDomLimits)
{
    PluginExecutionContext context;
    auto& executor = *m_plugin.executor;
    auto input = ReadFixture();
    input["RecvDepth"] = {{"Start", 1}, {"End", 2000}, {"NRz", 2001}};
    input["RecvRange"] = {{"Start", 1}, {"End", 2000}, {"NRr", 2000}};
    EXPECT_EQ(executor.Execute(MakeRequest(input.dump()), context).Code(), ExecutionCode::kUnavailable);
    input = ReadFixture();
    context.maxResultSize = 32;
    EXPECT_EQ(executor.Execute(MakeRequest(input.dump()), context).Code(), ExecutionCode::kUnavailable);

    // 小正文的大 capacity 也必须占用固定的工作预算。
    auto oversizedCapacity = MakeRequest("{}");
    oversizedCapacity.inputData.reserve(256U * 1024 * 1024);
    EXPECT_EQ(executor.Execute(oversizedCapacity, context).Code(), ExecutionCode::kUnavailable);

    // 正文约 4 MiB，SAX 按节点预留会超过 256 MiB，拒绝时尚未建立 DOM。
    std::string dense = "{\"Extra\":[";
    dense.reserve(5U * 1024 * 1024);
    for (std::size_t index = 0; index < 2U * 1024 * 1024; ++index) {
        dense += "0,";
    }
    dense.back() = ']';
    dense += '}';
    const auto rejectedDom = executor.Execute(MakeRequest(std::move(dense)), context);
    EXPECT_EQ(rejectedDom.Code(), ExecutionCode::kUnavailable);
    EXPECT_NE(rejectedDom.message.find("DOM"), std::string::npos);
}

TEST_F(FastAcousticPluginTest, ArrayAndCountAxesKeepTheSameGridAndExactResultLimit)
{
    PluginExecutionContext context;
    auto input = ReadFixture();
    auto countResult = m_plugin.executor->Execute(MakeRequest(input.dump()), context);
    ASSERT_TRUE(countResult.IsSucceeded()) << countResult.message;
    const auto expected = std::move(countResult).TakeResultData();
    input["RecvDepth"] = nlohmann::json::array({20.0, 50.0, 80.0});
    input["RecvRange"] = nlohmann::json::array({100.0, 300.0, 500.0, 700.0, 900.0});
    context.maxResultSize = expected.size();
    auto arrayResult = m_plugin.executor->Execute(MakeRequest(input.dump()), context);
    ASSERT_TRUE(arrayResult.IsSucceeded()) << arrayResult.message;
    EXPECT_EQ(std::move(arrayResult).TakeResultData(), expected);
    --context.maxResultSize;
    EXPECT_EQ(m_plugin.executor->Execute(MakeRequest(input.dump()), context).Code(), ExecutionCode::kUnavailable);
}

TEST_F(FastAcousticPluginTest, StopsBeforeParsingAndDistinguishesDeadline)
{
    auto& executor = *m_plugin.executor;
    PluginExecutionContext context;
    context.stopRequested = [] { return true; };
    EXPECT_EQ(executor.Execute(MakeRequest("{"), context).Code(), ExecutionCode::kCancelled);
    context.deadline = std::chrono::steady_clock::now();
    EXPECT_EQ(executor.Execute(MakeRequest("{"), context).Code(), ExecutionCode::kTimeout);
}

TEST_F(FastAcousticPluginTest, BinaryResultMatchesSerialBytesAndParallelNumericsAcrossReusedPool)
{
    auto& loaded = m_plugin;
    ASSERT_TRUE(loaded.executor);
    ThreadPool directPool(2);
    FastAcousticControl control;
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
            EXPECT_EQ(expected.NumThreads, threads);
            for (int repeat = 0; repeat < 5; ++repeat) {
                SCOPED_TRACE(repeat);
                auto outcome = loaded.executor->Execute(MakeRequest(input.dump()), context);
                ASSERT_TRUE(outcome.IsSucceeded()) << outcome.message;
                const auto encoded = std::move(outcome).TakeResultData();
                ASSERT_EQ(encoded.size(), kFieldHeaderSize + expected.TLout.size() * 8);
                ExpectHeader(encoded, expected);
                for (std::size_t index = 0; index < expected.TLout.size(); ++index) {
                    const auto offset = kFieldHeaderSize + index * 8;
                    if (threads == 1) {
                        std::uint64_t bits = 0;
                        std::memcpy(&bits, &expected.TLout[index], sizeof(bits));
                        EXPECT_EQ(ReadUnsigned(encoded, offset, 8), bits) << index;
                    } else {
                        const auto value = ReadFieldValue(encoded, offset);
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

TEST_F(FastAcousticPluginTest, MapsSolverFailureValuesAndReusesPoolAfterWorkerCancellation)
{
    auto& executor = *m_plugin.executor;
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
    EXPECT_TRUE(m_plugin.drainOwnedResources(std::chrono::steady_clock::now() + std::chrono::seconds(1)));
}

TEST_F(FastAcousticPluginTest, LogsMonotonicStagesAndRequestIdentity)
{
    std::ostringstream captured;
    auto sink = std::make_shared<spdlog::sinks::ostream_sink_mt>(captured);
    auto logger = std::make_shared<spdlog::logger>("prepared-field-test", sink);
    const auto previous = spdlog::default_logger();
    spdlog::set_default_logger(logger);
    {
        auto& executor = *m_plugin.executor;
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

TEST_F(FastAcousticPluginTest, FactoryRejectsInvalidDeploymentAndOwnsResources)
{
    EXPECT_FALSE(m_plugin.workflow);
    ASSERT_TRUE(m_plugin.drainOwnedResources);
    for (const auto threads : {0U, 9U}) {
        EXPECT_THROW(CreatePlugin(Descriptor(), (Configuration{threads, m_directory})), std::invalid_argument);
    }
    EXPECT_THROW(CreatePlugin(Descriptor(), Configuration{}), std::invalid_argument);
}

TEST_F(FastAcousticPluginTest, RestrictsRequestedThreadsToInstanceAndRuntimeBudgets)
{
    auto input = ReadFixture();
    input["NumThreads"] = 8;
    PluginExecutionContext context;
    for (const auto allowed : {1U, 2U, 8U}) {
        context.allowedThreads = allowed;
        auto outcome = m_plugin.executor->Execute(MakeRequest(input.dump()), context);
        ASSERT_TRUE(outcome.IsSucceeded()) << outcome.message;
        const auto bytes = std::move(outcome).TakeResultData();
        ASSERT_GE(bytes.size(), kFieldHeaderSize);
        EXPECT_EQ(ReadUnsigned(bytes, 16, 4), std::min(allowed, 2U));
    }
    context.allowedThreads = 0;
    EXPECT_EQ(m_plugin.executor->Execute(MakeRequest(input.dump()), context).Code(), ExecutionCode::kUnavailable);
}

}  // namespace
}  // namespace dcp::fast_acoustic_plugin
