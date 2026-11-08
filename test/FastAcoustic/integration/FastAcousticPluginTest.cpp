#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <iterator>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include <spdlog/sinks/ostream_sink.h>
#include <spdlog/spdlog.h>

#include "AcousticResultCbor.h"
#include "FastAcousticInternal.h"
#include "FastAcousticOutput.h"
#include "FastAcousticPlugin.h"
#include "ThreadPool.h"
#include "bhc_interface.h"
#include "plugins/framework/PluginTestFixture.h"
#include "plugins/framework/api/PluginExecutionConfig.h"
#include "plugins/framework/api/PluginExecutionContext.h"
#include "plugins/framework/execution/ExecutionRuntime.h"
#include "plugins/framework/execution/PluginRuntime.h"
#include "support/ExecutionFixture.h"
#include "support/ScopeExit.h"

namespace dcp::fast_acoustic_plugin {
namespace {
using execution_contract::ExecutionCode;

using execution_contract::PayloadEncoding;
using plugin::ExecutionRequest;
using plugin::PluginExecutionContext;

class FastAcousticPluginTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_directory =
            std::filesystem::temp_directory_path() /
            ("dcp-acoustic-plugin-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        m_plugin = std::make_shared<FastAcousticPlugin>(Configuration{m_directory});
        std::string error;
        ASSERT_TRUE(m_plugin->InitializeResources(ExecutionConfiguration(), error)) << error;
    }
    void TearDown() override
    {
        if (m_runtime) {
            m_runtime->RequestStop();
            test::RequireTestDrain(m_runtime->WaitStopped(), "声学正式运行时");
        }
        if (m_plugin) {
            test::RequireTestDrain(
                m_plugin->DrainResourcesUntil(std::chrono::steady_clock::now() + std::chrono::seconds(5)),
                "声学插件后台资源"
            );
        }
        m_runtime.reset();
        m_plugin = {};
        std::filesystem::remove_all(m_directory);
    }
    plugin::PluginExecutionConfig ExecutionConfiguration() const
    {
        const auto& limits = m_plugin->PublishedLimits();
        plugin::PluginExecutionConfig configuration;
        configuration.operations = {
            {m_plugin->Contract().operations.front(), limits.maxInputBytes, limits.maxResultBytes}
        };
        configuration.maxActiveExecutions = 2;
        configuration.maxLiveSessions = limits.maxActiveExecutions + limits.maxQueuedTasks;
        configuration.maxQueuedTasks = limits.maxQueuedTasks;
        configuration.maxQueuedInputBytes = limits.maxQueuedInputBytes;
        configuration.maxRetainedInputBytes = limits.maxInputBytes + limits.maxQueuedInputBytes;
        configuration.allowedThreads = 2;
        configuration.executionTimeout = std::chrono::milliseconds(0);
        return configuration;
    }
    void BuildRuntime()
    {
        plugin::PluginRuntimeOptions options;
        options.shutdown = std::make_shared<plugin::PluginShutdown>();
        options.configuration.instanceId = test::kTestInstanceId;
        options.configuration.execution = ExecutionConfiguration();
        options.authorize = [](const auto&, auto&) { return std::optional<execution_contract::ExecutionOutcome>{}; };
        m_runtime = std::make_unique<plugin::PluginRuntime>(m_plugin, options);
    }
    execution_contract::ExecutionAssignment Metadata(std::string operation) const
    {
        execution_contract::ExecutionAssignment metadata;
        metadata.selection = {m_plugin->Contract().release, std::move(operation)};
        metadata.binding = {
            "00000000-0000-4000-8000-000000000001", "00000000-0000-4000-8000-000000000001",
            "00000000-0000-4000-8000-000000000002", "00000000-0000-4000-8000-000000000003", test::kTestInstanceId
        };
        metadata.selectedOutputEncoding = PayloadEncoding::kCbor;
        metadata.requestId = "formal-prepared-input";
        return metadata;
    }
    std::filesystem::path m_directory;
    std::shared_ptr<FastAcousticPlugin> m_plugin;
    std::unique_ptr<plugin::PluginRuntime> m_runtime;
};

fast_acoustic_result::NumericArray Tl(std::string_view bytes)
{
    const auto view = fast_acoustic_result::Decode(bytes);
    const auto* part = view.Find(fast_acoustic_result::ResultKind::kTl);
    if (!part)
        throw std::runtime_error("CBOR正文缺少TL结果");
    return part->values;
}

void ExpectTl(std::string_view bytes, const std::vector<double>& expected)
{
    const auto result = fast_acoustic_result::Decode(bytes);
    ASSERT_EQ(result.parts.size(), 1U);
    EXPECT_EQ(result.parts.front().kind, fast_acoustic_result::ResultKind::kTl);
    EXPECT_EQ(result.parts.front().count, expected.size());
    ASSERT_EQ(result.parts.front().values.Size(), expected.size());
    for (std::size_t index = 0; index < expected.size(); ++index)
        EXPECT_NEAR(result.parts.front().values.Read<double>(index), expected[index], 1.0e-3);
}

std::uint64_t ReadTlBits(std::string_view bytes, std::size_t index)
{
    const auto value = Tl(bytes).Read<double>(index);
    std::uint64_t bits;
    std::memcpy(&bits, &value, sizeof(bits));
    return bits;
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
    ExecutionRequest request{"prepared-test", std::string("calculate"), std::move(body)};
    request.selectedOutputEncoding = PayloadEncoding::kCbor;
    return request;
}

TEST_F(FastAcousticPluginTest, PublishesJsonInputAndCborOutputForCalculate)
{
    const auto& descriptor = m_plugin->Contract();
    ASSERT_FALSE(descriptor.Validate());
    ASSERT_EQ(descriptor.operations.size(), 1);
    const auto& operation = descriptor.operations.front();
    EXPECT_EQ(operation.name, "calculate");
    EXPECT_EQ(operation.inputEncoding, PayloadEncoding::kJson);
    EXPECT_EQ(operation.outputEncoding, PayloadEncoding::kCbor);
    EXPECT_EQ(operation.outputEncodings, (std::vector{PayloadEncoding::kCbor}));
    EXPECT_EQ(m_plugin->PublishedLimits().maxActiveExecutions, 8);
    EXPECT_EQ(m_plugin->PublishedLimits().maxInputBytes, 60U * 1024 * 1024);
    EXPECT_EQ(m_plugin->PublishedLimits().maxResultBytes, 256U * 1024 * 1024);
}

TEST_F(FastAcousticPluginTest, UsesSelfDescribingCborAndEnforcesTheCompleteSelectedResultLimit)
{
    auto input = ReadFixture();
    auto primary = m_plugin->Execute(MakeRequest(input.dump()), {});
    ASSERT_TRUE(primary.IsSucceeded()) << primary.message;
    const auto primaryBytes = std::move(primary).TakeResultData();
    EXPECT_EQ(Tl(primaryBytes).Size(), 15U);
    EXPECT_EQ(fast_acoustic_result::Decode(primaryBytes).parts.size(), 1U);
    input["ResultParts"] = {"tl", "source_fields", "coordinates"};
    auto complete = m_plugin->Execute(MakeRequest(input.dump()), {});
    ASSERT_TRUE(complete.IsSucceeded()) << complete.message;
    const auto bytes = std::move(complete).TakeResultData();
    EXPECT_EQ(fast_acoustic_result::Decode(bytes).parts.size(), 3U);
    EXPECT_GT(bytes.size(), primaryBytes.size());
    PluginExecutionContext context;
    context.maxResultSize = bytes.size();
    EXPECT_TRUE(m_plugin->Execute(MakeRequest(input.dump()), context).IsSucceeded());
    --context.maxResultSize;
    EXPECT_EQ(m_plugin->Execute(MakeRequest(input.dump()), context).Code(), ExecutionCode::kUnavailable);
}

TEST_F(FastAcousticPluginTest, RejectsRemovedResultFormatAndInvalidResultSelection)
{
    auto input = ReadFixture();
    for (const auto& format :
         {nlohmann::json("btl1"), nlohmann::json("full"), nlohmann::json("unknown"), nlohmann::json(nullptr),
          nlohmann::json(0), nlohmann::json::object()}) {
        SCOPED_TRACE(format.dump());
        input["ResultFormat"] = format;
        EXPECT_EQ(m_plugin->Execute(MakeRequest(input.dump()), {}).Code(), ExecutionCode::kInvalidArgument);
    }
    input.erase("ResultFormat");
    for (const auto& parts :
         {nlohmann::json::array(), nlohmann::json("tl"), nlohmann::json::array({"tl", "tl"}),
          nlohmann::json::array({"rays"}), nlohmann::json::array({"unknown"})}) {
        SCOPED_TRACE(parts.dump());
        input["ResultParts"] = parts;
        EXPECT_EQ(m_plugin->Execute(MakeRequest(input.dump()), {}).Code(), ExecutionCode::kInvalidArgument);
    }
}

TEST_F(FastAcousticPluginTest, UsesProjectVersionAsReleaseVersion)
{
    const auto& descriptor = m_plugin->Contract();
    EXPECT_FALSE(descriptor.Validate());
    EXPECT_EQ(descriptor.release.pluginId, "dcp.acoustic");
    EXPECT_EQ(descriptor.release.version, DCP_FAST_ACOUSTIC_PLUGIN_VERSION);
}

TEST_F(FastAcousticPluginTest, IgnoresLegacyRequestThreadSelection)
{
    auto input = ReadFixture();
    const auto expected = m_plugin->Execute(MakeRequest(input.dump()), {}).TakeResultData();
    for (const auto& ignored :
         {nlohmann::json(nullptr), nlohmann::json("不再选择线程"), nlohmann::json(0), nlohmann::json(999999999999ULL)
         }) {
        input["NumThreads"] = ignored;
        auto result = m_plugin->Execute(MakeRequest(input.dump()), {});
        ASSERT_TRUE(result.IsSucceeded()) << result.message;
        EXPECT_EQ(std::move(result).TakeResultData(), expected);
    }
}

TEST_F(FastAcousticPluginTest, RunsEightTasksWithOneSharedPool)
{
    class ConcurrentProbe final : public plugin::Plugin
    {
    public:
        ConcurrentProbe(std::shared_ptr<FastAcousticPlugin> concrete, std::function<void()> enter)
            : Plugin(concrete->Contract(), "八任务并发探针", concrete->PublishedLimits())
            , m_concrete(std::move(concrete))
            , m_enter(std::move(enter))
        {
        }
        plugin::ExecutorOutcome Execute(const ExecutionRequest& request, const PluginExecutionContext& context) override
        {
            m_enter();
            return m_concrete->Execute(request, context);
        }

    private:
        std::shared_ptr<FastAcousticPlugin> m_concrete;
        std::function<void()> m_enter;
    };
    auto concrete = std::make_shared<FastAcousticPlugin>(Configuration{m_directory / "eight-tasks"});

    auto configuration = ExecutionConfiguration();
    configuration.maxActiveExecutions = 8;
    configuration.allowedThreads = 8;

    std::string error;
    ASSERT_TRUE(concrete->InitializeResources(configuration, error)) << error;
    test::ScopeExit drain([&] {
        test::RequireTestDrain(
            concrete->DrainResourcesUntil(std::chrono::steady_clock::now() + std::chrono::seconds(5)),
            "八任务共享求解池"
        );
    });
    std::mutex mutex;
    std::condition_variable condition;
    std::size_t arrived = 0;
    auto enter = [&] {
        std::unique_lock<std::mutex> lock(mutex);
        ++arrived;
        condition.notify_all();
        if (!condition.wait_for(lock, std::chrono::seconds(5), [&] { return arrived == 8; })) {
            throw std::runtime_error("八个任务未能同时进入业务执行");
        }
    };
    plugin::ExecutionRuntimeOptions options;
    dcp::plugin::test_fixture::ConfigureExecution(options, [&](auto& frozen) {
        frozen.execution.maxActiveExecutions = 8;
        frozen.execution.allowedThreads = 8;
    });
    options.admission = std::make_shared<plugin::RuntimeAdmission>(64, 64 * 1024 * 1024);
    std::array<std::promise<plugin::ExecutorOutcome>, 8> completed;
    plugin::ExecutionRuntime runtime(std::make_unique<ConcurrentProbe>(concrete, enter), options);
    std::vector<std::future<plugin::ExecutorOutcome>> results;
    std::vector<std::vector<double>> expected;
    ThreadPool reference(1);
    for (std::size_t index = 0; index < completed.size(); ++index) {
        auto input = ReadFixture();
        input["SrcDepth"] = {{"Start", 30 + index}, {"End", 30 + index}, {"NSz", 1}};
        input["RunType"] = std::array{"Coherent", "Incoherent", "SemiCoherent"}[index % 3];
        input["NumThreads"] = 1;
        bhc_interface native(reference);
        native.from_json_value(input);
        native.run();
        expected.push_back(CalculateFastAcousticTl(native));
        input["NumThreads"] = "客户端字段已废弃";
        results.push_back(completed[index].get_future());
        plugin::PluginExecutionBudget execution;
        execution.deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
        runtime.CalculateAsync(
            {"parallel-" + std::to_string(index), configuration.operations.front(), payload::Payload(input.dump())},
            std::move(execution),
            [&promise = completed[index]](plugin::ExecutorOutcome result) { promise.set_value(std::move(result)); }
        );
    }
    for (std::size_t index = 0; index < results.size(); ++index) {
        auto result = results[index].get();
        ASSERT_TRUE(result.IsSucceeded()) << result.message;
        const auto bytes = std::move(result).TakeResultData();
        ExpectTl(bytes, expected[index]);
        for (std::size_t cell = 0; cell < expected[index].size(); ++cell) {
            EXPECT_NEAR(Tl(bytes).Read<double>(cell), expected[index][cell], 1.0e-3);
        }
    }
    runtime.Stop();
    EXPECT_EQ(arrived, 8U);
    drain.Run();
}

TEST_F(FastAcousticPluginTest, EncodesSmallGridsAsOneSelfDescribingTlPart)
{
    const std::array<std::pair<std::uint32_t, std::uint32_t>, 3> grids{{{1, 1}, {2, 3}, {3, 5}}};
    for (const auto& [depthCount, rangeCount] : grids) {
        SCOPED_TRACE(std::to_string(depthCount) + "x" + std::to_string(rangeCount));
        auto input = ReadFixture();
        input["RecvDepth"] = nlohmann::json::array();
        input["RecvRange"] = nlohmann::json::array();
        for (std::uint32_t index = 0; index < depthCount; ++index) {
            input["RecvDepth"].push_back(20.0 + 10.0 * index);
        }
        for (std::uint32_t index = 0; index < rangeCount; ++index) {
            input["RecvRange"].push_back(100.0 + 100.0 * index);
        }
        auto outcome = m_plugin->Execute(MakeRequest(input.dump()), {});
        ASSERT_TRUE(outcome.IsSucceeded()) << outcome.message;
        const auto bytes = std::move(outcome).TakeResultData();
        EXPECT_EQ(Tl(bytes).Size(), depthCount * rangeCount);
        const auto result = fast_acoustic_result::Decode(bytes);
        EXPECT_EQ(result.parts.front().shape[0], depthCount);
        EXPECT_EQ(result.parts.front().shape[1], rangeCount);
        ASSERT_EQ(result.parts.size(), 1U);
        EXPECT_EQ(result.parts.front().kind, fast_acoustic_result::ResultKind::kTl);
        EXPECT_EQ(result.parts.front().count, depthCount * rangeCount);
    }
}

TEST_F(FastAcousticPluginTest, RejectsMalformedAndUnsupportedPhysicalMode)
{
    auto& executor = *m_plugin;
    PluginExecutionContext context;
    EXPECT_EQ(executor.Execute(MakeRequest("{}"), context).Code(), ExecutionCode::kInvalidArgument);
    EXPECT_EQ(executor.Execute(MakeRequest("{"), context).Code(), ExecutionCode::kInvalidArgument);
    EXPECT_EQ(executor.Execute(MakeRequest("[]"), context).Code(), ExecutionCode::kInvalidArgument);
    const auto nullRoot = executor.Execute(MakeRequest("null"), context);
    EXPECT_EQ(nullRoot.Code(), ExecutionCode::kInvalidArgument);
    EXPECT_FALSE(nullRoot.message.empty());
    auto input = ReadFixture();
    input["RunType"] = "Ray";
    EXPECT_TRUE(executor.Execute(MakeRequest(input.dump()), context).IsSucceeded());
    input["RunType"] = "unknown";
    EXPECT_EQ(executor.Execute(MakeRequest(input.dump()), context).Code(), ExecutionCode::kInvalidArgument);
    input["RunType"] = "Ray";
    input.erase("Angles");
    EXPECT_EQ(executor.Execute(MakeRequest(input.dump()), context).Code(), ExecutionCode::kInvalidArgument);
    input = ReadFixture();
    input["ModelCode"] = 19;
    EXPECT_EQ(executor.Execute(MakeRequest(input.dump()), context).Code(), ExecutionCode::kInvalidArgument);
    EXPECT_TRUE(m_plugin->DrainResourcesUntil(std::chrono::steady_clock::now() + std::chrono::seconds(1)));
}

TEST_F(FastAcousticPluginTest, RejectsEmptyAndUnrepresentableReceiverAxesAndRecovers)
{
    for (const auto& [axis, field] : {std::pair{"RecvRange", "NRr"}, std::pair{"RecvDepth", "NRz"}}) {
        auto input = ReadFixture();
        input["Angles"]["NumRays"] = 0;
        input[axis] = nlohmann::json::array();
        SCOPED_TRACE(axis);
        const auto empty = m_plugin->Execute(MakeRequest(input.dump()), {});
        EXPECT_EQ(empty.Code(), ExecutionCode::kInvalidArgument) << empty.message;
        for (const auto& count :
             {nlohmann::json(0), nlohmann::json(-1), nlohmann::json(std::numeric_limits<std::uint64_t>::max())}) {
            SCOPED_TRACE(count.dump());
            input[axis] = {{"Start", 1.0}, {"End", 2.0}, {field, count}};
            const auto outcome = m_plugin->Execute(MakeRequest(input.dump()), {});
            EXPECT_EQ(outcome.Code(), ExecutionCode::kInvalidArgument) << outcome.message;
        }
    }
    const auto recovered = m_plugin->Execute(MakeRequest(ReadFixture().dump()), {});
    EXPECT_TRUE(recovered.IsSucceeded()) << recovered.message;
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
    auto jsonOutput = Metadata("calculate");
    jsonOutput.selectedOutputEncoding = PayloadEncoding::kJson;
    const auto unsupportedOutput = m_runtime->PrepareTask(jsonOutput, 2, deadline);
    ASSERT_TRUE(std::holds_alternative<TaskOutcome>(unsupportedOutput));
    EXPECT_EQ(std::get<TaskOutcome>(unsupportedOutput).Code(), ExecutionCode::kInvalidArgument);
    EXPECT_TRUE(std::get<TaskOutcome>(unsupportedOutput).WasNotStarted());
    const auto oversized =
        m_runtime->PrepareTask(Metadata("calculate"), m_plugin->PublishedLimits().maxInputBytes + 1, deadline);
    ASSERT_TRUE(std::holds_alternative<TaskOutcome>(oversized));
    EXPECT_EQ(std::get<TaskOutcome>(oversized).Code(), ExecutionCode::kUnavailable);
    EXPECT_TRUE(std::get<TaskOutcome>(oversized).WasNotStarted());
    EXPECT_EQ(m_runtime->Snapshot().execution.running, 0U);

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
    EXPECT_EQ(std::get<TaskSuccess>(outcome.value).resultEncoding, PayloadEncoding::kCbor);
}

TEST_F(FastAcousticPluginTest, MissingRunTypeUsesCoherentWithoutChangingRequestBody)
{
    PluginExecutionContext context;
    auto input = ReadFixture();
    auto explicitResult = m_plugin->Execute(MakeRequest(input.dump()), context);
    ASSERT_TRUE(explicitResult.IsSucceeded()) << explicitResult.message;
    input.erase("RunType");
    const auto request = MakeRequest(input.dump());
    auto implicitResult = m_plugin->Execute(request, context);
    ASSERT_TRUE(implicitResult.IsSucceeded()) << implicitResult.message;
    EXPECT_EQ(std::move(implicitResult).TakeResultData(), std::move(explicitResult).TakeResultData());
    EXPECT_TRUE(request.Input().empty());
}

TEST_F(FastAcousticPluginTest, ArrayAndCountAxesKeepTheSameGridAndExactResultLimit)
{
    PluginExecutionContext context;
    auto input = ReadFixture();
    auto countResult = m_plugin->Execute(MakeRequest(input.dump()), context);
    ASSERT_TRUE(countResult.IsSucceeded()) << countResult.message;
    const auto expected = std::move(countResult).TakeResultData();
    input["RecvDepth"] = nlohmann::json::array({20.0, 50.0, 80.0});
    input["RecvRange"] = nlohmann::json::array({100.0, 300.0, 500.0, 700.0, 900.0});
    context.maxResultSize = expected.size();
    auto arrayResult = m_plugin->Execute(MakeRequest(input.dump()), context);
    ASSERT_TRUE(arrayResult.IsSucceeded()) << arrayResult.message;
    EXPECT_EQ(std::move(arrayResult).TakeResultData(), expected);
    --context.maxResultSize;
    EXPECT_EQ(m_plugin->Execute(MakeRequest(input.dump()), context).Code(), ExecutionCode::kUnavailable);
}

TEST_F(FastAcousticPluginTest, StopsBeforeParsingAndDistinguishesDeadline)
{
    auto& executor = *m_plugin;
    PluginExecutionContext context;
    context.stopRequested = [] { return true; };
    EXPECT_EQ(executor.Execute(MakeRequest("{"), context).Code(), ExecutionCode::kCancelled);
    context.deadline = std::chrono::steady_clock::now();
    EXPECT_EQ(executor.Execute(MakeRequest("{"), context).Code(), ExecutionCode::kTimeout);
}

TEST_F(FastAcousticPluginTest, ExactByteBudgetAndPreExecutionStopDoNotPublishPayload)
{
    const auto body = ReadFixture().dump();
    auto baseline = m_plugin->Execute(MakeRequest(body), {});
    ASSERT_TRUE(baseline.IsSucceeded()) << baseline.message;
    const auto expected = std::move(baseline).TakeResultData();
    PluginExecutionContext context;
    context.maxResultSize = expected.size();
    auto exact = m_plugin->Execute(MakeRequest(body), context);
    ASSERT_TRUE(exact.IsSucceeded()) << exact.message;
    EXPECT_EQ(std::move(exact).TakeResultData(), expected);
    --context.maxResultSize;
    const auto oversized = m_plugin->Execute(MakeRequest(body), context);
    ASSERT_FALSE(oversized.IsSucceeded());
    EXPECT_EQ(oversized.Code(), ExecutionCode::kUnavailable);
    context.maxResultSize = fast_acoustic_result::kMaxResultBytes;
    context.stopRequested = [] { return true; };
    const auto stopped = m_plugin->Execute(MakeRequest(body), context);
    ASSERT_FALSE(stopped.IsSucceeded());
    EXPECT_EQ(stopped.Code(), ExecutionCode::kCancelled);
    context.deadline = std::chrono::steady_clock::now();
    const auto expired = m_plugin->Execute(MakeRequest(body), context);
    ASSERT_FALSE(expired.IsSucceeded());
    EXPECT_EQ(expired.Code(), ExecutionCode::kTimeout);
}

TEST_F(FastAcousticPluginTest, EncodingCancellationAndDeadlineDiscardPartialPayloadAndKeepStatisticsAndPool)
{
    auto input = ReadFixture();
    input["Angles"] = {{"Start", -45}, {"End", 45}, {"NumRays", 9}};
    input["RecvDepth"] = {{"Start", 50}, {"End", 50}, {"NRz", 1}};
    input["RecvRange"] = {{"Start", 100.0}, {"End", 900.0}, {"NRr", 5000}};
    input["SSP"]["Dim1"]["C"] = {1500.0, 1500.0, 1500.0};
    input["ResultParts"] = {"source_fields"};
    const auto body = input.dump();
    auto baselineRequest = MakeRequest(body);
    std::size_t completedChecks = 0;
    PluginExecutionContext baselineContext;
    baselineContext.stopRequested = [&] {
        if (baselineRequest.Input().empty())
            ++completedChecks;
        return false;
    };
    auto baseline = m_plugin->Execute(baselineRequest, baselineContext);
    ASSERT_TRUE(baseline.IsSucceeded()) << baseline.message;
    ASSERT_GT(completedChecks, 3U);
    const auto stopCheck = completedChecks - 1;
    const auto expected = std::move(baseline).TakeResultData();

    std::ostringstream captured;
    auto sink = std::make_shared<spdlog::sinks::ostream_sink_mt>(captured);
    auto logger = std::make_shared<spdlog::logger>("encoding-stop-test", sink);
    const auto previous = spdlog::default_logger();
    test::ScopeExit restoreLogger([&] {
        test::RequireTestDrain(
            m_plugin->DrainResourcesUntil(std::chrono::steady_clock::now() + std::chrono::seconds(5)),
            "编码停止日志捕获期间的声学插件后台资源"
        );
        spdlog::set_default_logger(previous);
    });
    spdlog::set_default_logger(logger);
    for (const bool expire : {false, true}) {
        SCOPED_TRACE(expire ? "编码期限" : "编码取消");
        auto request = MakeRequest(body);
        request.requestId = expire ? "encoding-deadline" : "encoding-cancelled";
        PluginExecutionContext context;
        std::size_t checks = 0;
        context.stopRequested = [&] {
            // 仅计解析并释放原文后的算法接入检查；JSON 解析事件数量不属于此断言。
            if (!request.Input().empty())
                return false;
            ++checks;
            // 最后一次为完整交付前检查；提前一片段触发取消，期限在前一片段设为过期。
            if (expire && checks == stopCheck - 1)
                context.deadline = std::chrono::steady_clock::now() - std::chrono::milliseconds(1);
            return !expire && checks == stopCheck;
        };
        const auto stopped = m_plugin->Execute(request, context);
        ASSERT_FALSE(stopped.IsSucceeded());
        EXPECT_EQ(stopped.Code(), expire ? ExecutionCode::kTimeout : ExecutionCode::kCancelled);
        EXPECT_EQ(checks, expire ? stopCheck - 1 : stopCheck);
        auto recovered = m_plugin->Execute(MakeRequest(body), {});
        ASSERT_TRUE(recovered.IsSucceeded()) << recovered.message;
        EXPECT_EQ(std::move(recovered).TakeResultData(), expected);
    }
    restoreLogger.Run();
    const auto text = captured.str();
    for (const auto* requestId : {"encoding-cancelled", "encoding-deadline"}) {
        SCOPED_TRACE(requestId);
        const auto marker = std::string("request_id=") + requestId + " ";
        std::istringstream lines(text);
        std::string executionLine;
        for (std::string line; std::getline(lines, line);) {
            if (line.find(marker) != std::string::npos && line.find("Bellhop 断面耗时：") != std::string::npos) {
                executionLine = std::move(line);
                break;
            }
        }
        ASSERT_FALSE(executionLine.empty());
        for (const std::string_view field : {"solve_ms=", "result_encode_ms="}) {
            const auto offset = executionLine.find(field);
            ASSERT_NE(offset, std::string::npos);
            EXPECT_GT(std::stod(executionLine.substr(offset + field.size())), 0);
        }
        EXPECT_NE(executionLine.find("result_bytes=0 "), std::string::npos);
        EXPECT_NE(executionLine.find("actual_threads=1"), std::string::npos);
    }
}

TEST_F(FastAcousticPluginTest, CborResultMatchesSerialValuesAndParallelNumericsAcrossReusedPool)
{
    auto& loaded = m_plugin;
    ASSERT_TRUE(loaded);
    ThreadPool directPool(2);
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
            bhc_interface native(directPool);
            native.from_json_value(input);
            native.run();
            const auto expected = CalculateFastAcousticTl(native);
            EXPECT_EQ(native.getNumThreads(), threads);
            for (int repeat = 0; repeat < 5; ++repeat) {
                SCOPED_TRACE(repeat);
                auto outcome = loaded->Execute(MakeRequest(input.dump()), context);
                ASSERT_TRUE(outcome.IsSucceeded()) << outcome.message;
                const auto encoded = std::move(outcome).TakeResultData();
                ASSERT_EQ(Tl(encoded).Size(), expected.size());
                ExpectTl(encoded, expected);
                for (std::size_t index = 0; index < expected.size(); ++index) {
                    if (threads == 1) {
                        std::uint64_t bits = 0;
                        std::memcpy(&bits, &expected[index], sizeof(bits));
                        EXPECT_EQ(ReadTlBits(encoded, index), bits) << index;
                    } else {
                        const auto value = Tl(encoded).Read<double>(index);
                        EXPECT_TRUE(std::isfinite(value));
                        EXPECT_NEAR(value, expected[index], kParallelToleranceDb) << index;
                    }
                }
            }
        }
    }
    EXPECT_TRUE(loaded->DrainResourcesUntil(std::chrono::steady_clock::now() + std::chrono::seconds(1)));
    EXPECT_TRUE(loaded->DrainResourcesUntil(std::chrono::steady_clock::now() + std::chrono::seconds(1)));
    EXPECT_TRUE(directPool.CloseAndDrainUntil(std::chrono::steady_clock::now() + std::chrono::seconds(1)));
}

TEST_F(FastAcousticPluginTest, MapsSolverFailureValuesAndReusesPool)
{
    auto& executor = *m_plugin;
    PluginExecutionContext context;
    context.allowedThreads = 2;
    auto input = ReadFixture();
    input["SSP"]["Dim1"]["Depth"] = "类型错误";
    EXPECT_EQ(executor.Execute(MakeRequest(input.dump()), context).Code(), ExecutionCode::kInvalidArgument);

    EXPECT_TRUE(executor.Execute(MakeRequest(ReadFixture().dump()), context).IsSucceeded());
    EXPECT_TRUE(m_plugin->DrainResourcesUntil(std::chrono::steady_clock::now() + std::chrono::seconds(1)));
}

TEST_F(FastAcousticPluginTest, SolverDoesNotPollRequestStopState)
{
    PluginExecutionContext context;
    context.allowedThreads = 2;
    const auto caller = std::this_thread::get_id();
    std::atomic<int> queries{0};
    std::atomic<bool> queriedOnWorker{false};
    context.stopRequested = [&] {
        ++queries;
        if (std::this_thread::get_id() != caller) {
            queriedOnWorker = true;
        }
        return false;
    };
    auto input = ReadFixture();
    int boundaryQueries = 0;
    for (const auto rays : {81, 10000}) {
        SCOPED_TRACE(rays);
        input["Angles"]["NumRays"] = rays;
        queries = 0;
        const auto outcome = m_plugin->Execute(MakeRequest(input.dump()), context);
        ASSERT_TRUE(outcome.IsSucceeded()) << outcome.message;
        EXPECT_FALSE(queriedOnWorker.load());
        if (rays == 81) {
            boundaryQueries = queries.load();
            EXPECT_GT(boundaryQueries, 0);
        } else {
            EXPECT_EQ(queries.load(), boundaryQueries);
        }
    }
}

TEST_F(FastAcousticPluginTest, LogsMonotonicStagesAndRequestIdentity)
{
    std::ostringstream captured;
    auto sink = std::make_shared<spdlog::sinks::ostream_sink_mt>(captured);
    auto logger = std::make_shared<spdlog::logger>("prepared-field-test", sink);
    const auto previous = spdlog::default_logger();
    // sink 只借用 captured；所有异步快照日志退出后才能恢复 logger、读取或析构该流。
    test::ScopeExit restoreLogger([&] {
        test::RequireTestDrain(
            m_plugin->DrainResourcesUntil(std::chrono::steady_clock::now() + std::chrono::seconds(5)),
            "日志捕获期间的声学插件后台资源"
        );
        spdlog::set_default_logger(previous);
    });
    spdlog::set_default_logger(logger);
    {
        auto& executor = *m_plugin;
        PluginExecutionContext context;
        context.taskId = "task-prepared";
        context.rootTaskId = "root-prepared";
        const auto outcome = executor.Execute(MakeRequest("{"), context);
        EXPECT_EQ(outcome.Code(), ExecutionCode::kInvalidArgument);
    }
    restoreLogger.Run();
    const auto text = captured.str();
    EXPECT_NE(text.find("request_id=prepared-test"), std::string::npos);
    EXPECT_NE(text.find("task_id=task-prepared"), std::string::npos);
    for (const auto* field :
         {"input_parse_ms=", "solve_ms=", "result_encode_ms=", "total_ms=", "input_bytes=", "result_bytes=",
          "actual_threads="}) {
        EXPECT_NE(text.find(field), std::string::npos);
    }
}

TEST_F(FastAcousticPluginTest, EntityDefersResourceInitializationAndRejectsInvalidDeployment)
{
    for (const auto concurrency : {0U}) {
        FastAcousticPlugin invalid(Configuration{m_directory});
        auto configuration = ExecutionConfiguration();
        configuration.maxActiveExecutions = concurrency;
        std::string error;
        EXPECT_FALSE(invalid.InitializeResources(configuration, error));
        EXPECT_NE(error.find("max_running"), std::string::npos);
    }
    FastAcousticPlugin uninitialized(Configuration{});
    PluginExecutionContext context;
    EXPECT_EQ(uninitialized.Execute(MakeRequest("{}"), context).Code(), ExecutionCode::kUnavailable);
    std::string error;
    EXPECT_FALSE(uninitialized.InitializeResources(ExecutionConfiguration(), error));
    EXPECT_NE(error.find("snapshot_directory"), std::string::npos);
    EXPECT_TRUE(uninitialized.DrainResourcesUntil(std::chrono::steady_clock::now()));
    EXPECT_FALSE(m_plugin->InitializeResources(ExecutionConfiguration(), error));
    EXPECT_NE(error.find("已初始化"), std::string::npos);
}

TEST_F(FastAcousticPluginTest, UsesConfiguredConcurrencyBeyondEightAndAcceptsAutomaticRays)
{
    FastAcousticPlugin configured(Configuration{m_directory / "sixteen-workers", 16});
    EXPECT_EQ(configured.PublishedLimits().maxActiveExecutions, 16U);
    auto configuration = ExecutionConfiguration();
    configuration.maxActiveExecutions = 16;
    configuration.allowedThreads = 16;
    std::string error;
    ASSERT_TRUE(configured.InitializeResources(configuration, error)) << error;
    test::ScopeExit drain([&] {
        test::RequireTestDrain(
            configured.DrainResourcesUntil(std::chrono::steady_clock::now() + std::chrono::seconds(5)),
            "十六线程声学插件"
        );
    });
    PluginExecutionContext context;
    context.allowedThreads = 16;
    auto input = ReadFixture();
    input["Angles"]["NumRays"] = 0;
    const auto outcome = configured.Execute(MakeRequest(input.dump()), context);
    ASSERT_TRUE(outcome.IsSucceeded()) << outcome.message;
}

TEST_F(FastAcousticPluginTest, ClosedResourcesRequireANewPluginGeneration)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    ASSERT_TRUE(m_plugin->DrainResourcesUntil(deadline));
    std::string error;
    EXPECT_FALSE(m_plugin->InitializeResources(ExecutionConfiguration(), error));
    auto next = std::make_unique<FastAcousticPlugin>(Configuration{m_directory}, "下一代声学实例");
    ASSERT_TRUE(next->InitializeResources(ExecutionConfiguration(), error)) << error;
    EXPECT_EQ(next->DisplayName(), "下一代声学实例");
    EXPECT_EQ(next->Contract(), m_plugin->Contract());
    EXPECT_EQ(next->PublishedLimits().maxQueuedInputBytes, 64U * 1024 * 1024);
    EXPECT_EQ(next->Execute(MakeRequest("{}"), {}).Code(), ExecutionCode::kInvalidArgument);
    const auto recovered = next->Execute(MakeRequest(ReadFixture().dump()), {});
    EXPECT_TRUE(recovered.IsSucceeded()) << recovered.message;
    EXPECT_TRUE(next->DrainResourcesUntil(deadline));
}

TEST_F(FastAcousticPluginTest, RestrictsRequestedThreadsToInstanceAndRuntimeBudgets)
{
    std::ostringstream captured;
    auto sink = std::make_shared<spdlog::sinks::ostream_sink_mt>(captured);
    auto logger = std::make_shared<spdlog::logger>("thread-budget-test", sink);
    const auto previous = spdlog::default_logger();
    // 日志流被 sink 借用；后台资源退出后才恢复 logger 并读取本次执行记录。
    test::ScopeExit restoreLogger([&] {
        test::RequireTestDrain(
            m_plugin->DrainResourcesUntil(std::chrono::steady_clock::now() + std::chrono::seconds(5)),
            "线程配额日志捕获期间的声学插件后台资源"
        );
        spdlog::set_default_logger(previous);
    });
    spdlog::set_default_logger(logger);
    auto input = ReadFixture();
    input["NumThreads"] = 8;
    PluginExecutionContext context;
    for (const auto allowed : {1U, 2U, 8U}) {
        context.allowedThreads = allowed;
        auto request = MakeRequest(input.dump());
        request.requestId = "thread-budget-" + std::to_string(allowed);
        auto outcome = m_plugin->Execute(request, context);
        ASSERT_TRUE(outcome.IsSucceeded()) << outcome.message;
        const auto bytes = std::move(outcome).TakeResultData();
        EXPECT_EQ(Tl(bytes).Size(), 15U);
    }
    context.allowedThreads = 0;
    auto request = MakeRequest(input.dump());
    request.requestId = "thread-budget-zero";
    EXPECT_EQ(m_plugin->Execute(request, context).Code(), ExecutionCode::kUnavailable);
    restoreLogger.Run();
    const auto text = captured.str();
    for (const auto allowed : {1U, 2U, 8U}) {
        SCOPED_TRACE(allowed);
        const auto marker = "request_id=thread-budget-" + std::to_string(allowed) + " ";
        std::istringstream lines(text);
        std::string executionLine;
        for (std::string line; std::getline(lines, line);) {
            if (line.find(marker) != std::string::npos && line.find("Bellhop 断面耗时：") != std::string::npos) {
                executionLine = std::move(line);
                break;
            }
        }
        ASSERT_FALSE(executionLine.empty()) << marker;
        constexpr std::string_view kActualThreadsField = "actual_threads=";
        const auto actualThreadsOffset = executionLine.find(kActualThreadsField);
        ASSERT_NE(actualThreadsOffset, std::string::npos);
        EXPECT_EQ(
            executionLine.substr(actualThreadsOffset),
            std::string(kActualThreadsField) + std::to_string(std::min(allowed, 2U))
        );
    }
}
}  // namespace
}  // namespace dcp::fast_acoustic_plugin
