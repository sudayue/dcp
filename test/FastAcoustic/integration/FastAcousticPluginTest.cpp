#include <algorithm>
#include <array>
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
#include "FastAcousticPlugin.h"
#include "ThreadPool.h"
#include "plugins/framework/application/PluginHostApp.h"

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
        m_plugin = CreatePlugin(Descriptor(std::string(64, 'a')), Configuration{2, m_directory});
    }
    void TearDown() override
    {
        EXPECT_TRUE(m_plugin.drainOwnedResources(std::chrono::steady_clock::now() + std::chrono::seconds(5)));
        m_plugin = {};
        std::filesystem::remove_all(m_directory);
    }
    std::filesystem::path m_directory;
    plugin::LoadedPlugin m_plugin;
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
    return {"prepared-test", std::string("calculate"), PayloadEncoding::kJson, std::move(body)};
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
    const auto descriptor = Descriptor(std::string(64, 'a'));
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

TEST_F(FastAcousticPluginTest, DistinguishesBuildsWithoutChangingProjectVersion)
{
    const std::string firstDigest(64, 'a');
    const std::string secondDigest(64, 'b');
    const auto first = Descriptor(firstDigest);
    const auto repeated = Descriptor(firstDigest);
    const auto second = Descriptor(secondDigest);
    EXPECT_FALSE(first.Validate());
    EXPECT_FALSE(second.Validate());
    EXPECT_EQ(first.release.version, std::string(DCP_FAST_ACOUSTIC_PLUGIN_VERSION) + "+sha256." + firstDigest);
    EXPECT_EQ(first.release.version, repeated.release.version);
    EXPECT_NE(first.release.version, second.release.version);
    EXPECT_EQ(first.release.packageDigest, firstDigest);
    EXPECT_EQ(second.release.packageDigest, secondDigest);
    const auto identityOnly = Descriptor({});
    EXPECT_EQ(identityOnly.release.pluginId, first.release.pluginId);
    EXPECT_EQ(identityOnly.release.version, DCP_FAST_ACOUSTIC_PLUGIN_VERSION);
    EXPECT_TRUE(identityOnly.Validate());
}

TEST_F(FastAcousticPluginTest, RejectsWrongContractMalformedAndUnsupportedMode)
{
    auto& executor = *m_plugin.executor;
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
    EXPECT_TRUE(m_plugin.drainOwnedResources(std::chrono::steady_clock::now() + std::chrono::seconds(1)));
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
        EXPECT_THROW(
            CreatePlugin(Descriptor(std::string(64, 'b')), (Configuration{threads, m_directory})), std::invalid_argument
        );
    }
    EXPECT_THROW(CreatePlugin(Descriptor(std::string(64, 'b')), Configuration{}), std::invalid_argument);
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
