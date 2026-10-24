#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <brpc/http_method.h>
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "../PluginTestFixture.h"
#include "HttpClient.h"
#include "application/PlatformApp.h"
#include "infra/identity/Uuid.h"
#include "plugins/framework/application/PluginHostApp.h"
#include "plugins/framework/execution/ExecutionRuntime.h"
#include "support/PortUtils.h"
#include "support/ScopeExit.h"

namespace dcp::plugin {
namespace {
using namespace std::chrono_literals;
using Json = nlohmann::json;

struct LocalTrace
{
    std::string stage;
    std::string taskId;
    std::string rootTaskId;
    std::thread::id thread;
};

class ExecutionProbe final
{
public:
    template <typename TWork>
    int Locally(const std::string& stage, const PluginExecutionContext& context, TWork work)
    {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            ++m_active;
            m_peak = std::max(m_peak, m_active);
            m_trace.push_back({stage, context.TaskId(), context.RootTaskId(), std::this_thread::get_id()});
        }
        // 保持真实业务区间可观察，竞争请求若越过插件本地额度会在此形成重叠。
        std::this_thread::sleep_for(2ms);
        const auto result = work();
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            --m_active;
        }
        return result;
    }

    std::pair<int, std::vector<LocalTrace>> Snapshot()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return {m_peak, m_trace};
    }

private:
    std::mutex m_mutex;
    int m_active = 0;
    int m_peak = 0;
    std::vector<LocalTrace> m_trace;
};

class MixedExecutionPlugin final : public Plugin
{
public:
    MixedExecutionPlugin(std::string pluginId, std::string childPluginId, std::shared_ptr<ExecutionProbe> probe)
        : Plugin(
              {{std::move(pluginId), "1.0.0"},
               {{"calculate", PayloadEncoding::kJson, PayloadEncoding::kJson},
                {"double", PayloadEncoding::kJson, PayloadEncoding::kJson}}},
              "统一执行纵向测试", {1, 8, 4096, 1024, 1024}
          )
        , m_childPluginId(std::move(childPluginId))
        , m_probe(std::move(probe))
    {
    }

    ExecutorOutcome Execute(const ExecutionRequest& request, const PluginExecutionContext& context) override
    {
        auto value = Json::parse(request.Input()).at("value").get<int>();
        if (request.operation == "double") {
            value = m_probe->Locally("child", context, [value] { return value * 2; });
            return ExecutorOutcome::Succeeded(Json{{"value", value}}.dump());
        }
        value = m_probe->Locally("before", context, [value] { return value + 1; });
        auto first = context.ForPlugin(m_childPluginId).Call("double", Json{{"value", value}}.dump());
        if (!first.IsSucceeded()) {
            return ExecutorOutcome::Failed(first.Code(), first.message, {}, std::nullopt, first.ExecutionMayContinue());
        }
        value = Json::parse(std::move(first).TakeResultData()).at("value").get<int>();
        value = m_probe->Locally("between", context, [value] { return value + 3; });
        auto second = context.ForPlugin(m_childPluginId).Call("double", Json{{"value", value}}.dump());
        if (!second.IsSucceeded()) {
            return ExecutorOutcome::Failed(
                second.Code(), second.message, {}, std::nullopt, second.ExecutionMayContinue()
            );
        }
        value = Json::parse(std::move(second).TakeResultData()).at("value").get<int>();
        value = m_probe->Locally("after", context, [value] { return value + 5; });
        return ExecutorOutcome::Succeeded(Json{{"value", value}}.dump());
    }

private:
    const std::string m_childPluginId;
    const std::shared_ptr<ExecutionProbe> m_probe;
};

class UnifiedExecutionTest : public ::testing::TestWithParam<bool>
{
protected:
    void SetUp() override
    {
        m_directory = std::filesystem::temp_directory_path() / ("dcp-unified-execution-" + GenerateUuidV4());
    }
    void TearDown() override { std::filesystem::remove_all(m_directory); }

    PlatformOptions PlatformConfiguration()
    {
        PlatformOptions options;
        options.memoryMaxBytes = 2ULL * 1024 * 1024 * 1024;
        options.managedMemoryBytes = 1024ULL * 1024 * 1024;
        options.rpcEndpoint = "127.0.0.1:" + std::to_string(test::AllocateAvailablePort());
        options.httpPort = test::AllocateAvailablePort();
        options.maxLiveSessions = 8;
        options.invocationTimeout = 5s;
        options.shutdownTimeout = 3s;
        options.projection.dbPath = m_directory / "projection.db";
        options.results.directory = m_directory / "results";
        options.results.minFreeSize = 0;
        options.payloadDirectory = m_directory / "platform-cache";
        return options;
    }

    PluginProcessOptions HostConfiguration(const std::string& platformEndpoint, const std::string& name)
    {
        PluginProcessOptions options;
        options.memoryMaxBytes = 2ULL * 1024 * 1024 * 1024;
        options.managedMemoryBytes = 1536ULL * 1024 * 1024;
        options.endpoint = "127.0.0.1:" + std::to_string(test::AllocateAvailablePort());
        options.platformEndpoint = platformEndpoint;
        options.heartbeatInterval = 20ms;
        options.executionTimeout = 0ms;
        options.shutdownTimeout = 3s;
        options.maxLiveSessions = 8;
        options.payloadDirectory = m_directory / name;
        return options;
    }

    bool WaitDiscovered(test::HttpClient& http, const std::string& pluginId)
    {
        const auto deadline = std::chrono::steady_clock::now() + 3s;
        while (std::chrono::steady_clock::now() < deadline) {
            const auto reply = http.Request(brpc::HTTP_METHOD_GET, "/api/dcp/v4/plugins/" + pluginId);
            if (reply.response && reply.response->statusCode == 200) {
                return true;
            }
            std::this_thread::sleep_for(5ms);
        }
        return false;
    }

    std::filesystem::path m_directory;
};

TEST_P(UnifiedExecutionTest, MixedExecutionResumesOnOriginalThreadWithinLocalActivityLimit)
{
    const bool separateInstance = GetParam();
    const std::string parentId = "test.unified.parent";
    const std::string childId = separateInstance ? "test.unified.child" : parentId;
    auto probe = std::make_shared<ExecutionProbe>();
    const auto options = PlatformConfiguration();
    PlatformApp platform(options);
    PluginHostApp parent(HostConfiguration(options.rpcEndpoint, "parent-cache"), [=](std::string&) {
        return std::make_unique<MixedExecutionPlugin>(parentId, childId, probe);
    });
    std::unique_ptr<PluginHostApp> child;
    if (separateInstance) {
        child =
            std::make_unique<PluginHostApp>(HostConfiguration(options.rpcEndpoint, "child-cache"), [=](std::string&) {
                return std::make_unique<MixedExecutionPlugin>(childId, childId, probe);
            });
    }
    test::ScopeExit cleanup([&] {
        platform.Close();
        if (child) {
            test::RequireTestDrain(child->Stop(), "统一执行子插件");
        }
        test::RequireTestDrain(parent.Stop(), "统一执行父插件");
        test::RequireTestDrain(platform.Stop(), "统一执行平台");
    });
    std::string error;
    ASSERT_TRUE(platform.Start(error)) << error;
    ASSERT_TRUE(parent.Start(error)) << error;
    if (child) {
        ASSERT_TRUE(child->Start(error)) << error;
    }
    test::HttpClient discovery("127.0.0.1", options.httpPort);
    ASSERT_TRUE(WaitDiscovered(discovery, parentId));
    ASSERT_TRUE(WaitDiscovered(discovery, childId));

    // 两个根任务竞争父插件本地额度；每个任务都在唯一 Execute 中计算、等待并恢复两次。
    auto invoke = [port = options.httpPort, parentId](int value) {
        test::HttpClient http("127.0.0.1", port, 7000);
        return http.Request(
            brpc::HTTP_METHOD_POST, "/api/dcp/v4/plugins/" + parentId + "/calculate", Json{{"value", value}}.dump(),
            "application/json"
        );
    };
    auto first = std::async(std::launch::async, invoke, 10);
    auto second = std::async(std::launch::async, invoke, 20);
    for (auto* pending : {&first, &second}) {
        ASSERT_EQ(pending->wait_for(8s), std::future_status::ready);
    }
    auto firstReply = first.get();
    auto secondReply = second.get();
    if (!firstReply.response) {
        FAIL() << firstReply.transportError;
        return;
    }
    if (!secondReply.response) {
        FAIL() << secondReply.transportError;
        return;
    }
    ASSERT_EQ(firstReply.response->statusCode, 200) << firstReply.response->body;
    ASSERT_EQ(secondReply.response->statusCode, 200) << secondReply.response->body;
    EXPECT_EQ(Json::parse(firstReply.response->body).at("value"), 55);
    EXPECT_EQ(Json::parse(secondReply.response->body).at("value"), 95);

    const auto [peak, trace] = probe->Snapshot();
    EXPECT_LE(peak, separateInstance ? 2 : 1);
    EXPECT_GE(peak, 1);
    ASSERT_EQ(trace.size(), 10U);
    std::map<std::string, std::vector<LocalTrace>> roots;
    for (const auto& entry : trace) {
        ASSERT_FALSE(entry.taskId.empty());
        ASSERT_FALSE(entry.rootTaskId.empty());
        roots[entry.rootTaskId].push_back(entry);
    }
    ASSERT_EQ(roots.size(), 2U);
    for (const auto& [rootTaskId, events] : roots) {
        ASSERT_EQ(events.size(), 5U);
        EXPECT_EQ(events[0].stage, "before");
        EXPECT_EQ(events[1].stage, "child");
        EXPECT_EQ(events[2].stage, "between");
        EXPECT_EQ(events[3].stage, "child");
        EXPECT_EQ(events[4].stage, "after");
        EXPECT_EQ(events[0].taskId, rootTaskId);
        EXPECT_EQ(events[2].taskId, rootTaskId);
        EXPECT_EQ(events[4].taskId, rootTaskId);
        EXPECT_EQ(events[0].thread, events[2].thread);
        EXPECT_EQ(events[0].thread, events[4].thread);
        EXPECT_NE(events[1].taskId, rootTaskId);
        EXPECT_NE(events[3].taskId, rootTaskId);
        EXPECT_NE(events[1].taskId, events[3].taskId);
    }
}

INSTANTIATE_TEST_SUITE_P(
    SingleActivity, UnifiedExecutionTest, ::testing::Bool(),
    [](const ::testing::TestParamInfo<bool>& info) { return info.param ? "SeparateInstances" : "SameInstance"; }
);

/** @brief 闸门保持真实算法尚未返回，使并发断言不依赖采样速度。 */
class ConcurrentExecutionGate final
{
public:
    void Enter(std::size_t plugin)
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        ++m_entered[plugin];
        ++m_active[plugin];
        const auto ticket = m_nextTicket++;
        m_peak[plugin] = std::max(m_peak[plugin], m_active[plugin]);
        m_changed.notify_all();
        m_changed.wait(lock, [this, ticket] { return m_open || ticket < m_released; });
        --m_active[plugin];
    }
    bool WaitBothFull()
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        return m_changed.wait_for(lock, 5s, [this] { return m_active[0] == 8 && m_active[1] == 8; });
    }
    bool WaitEntered(std::size_t plugin, std::size_t count)
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        return m_changed.wait_for(lock, 2s, [this, plugin, count] { return m_entered[plugin] >= count; });
    }
    void Open()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_open = true;
        m_changed.notify_all();
    }
    void ReleaseOne()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        ++m_released;
        m_changed.notify_all();
    }
    std::pair<std::size_t, std::size_t> Counts(std::size_t plugin)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return {m_entered[plugin], m_peak[plugin]};
    }

private:
    std::mutex m_mutex;
    std::condition_variable m_changed;
    std::array<std::size_t, 2> m_entered{};
    std::array<std::size_t, 2> m_active{};
    std::array<std::size_t, 2> m_peak{};
    bool m_open = false;
    std::size_t m_nextTicket = 0;
    std::size_t m_released = 0;
};

class ConcurrentExecutionPlugin final : public Plugin
{
public:
    ConcurrentExecutionPlugin(std::string id, std::size_t index, std::shared_ptr<ConcurrentExecutionGate> gate)
        : Plugin(
              {{std::move(id), "1.0.0"}, {{"calculate", PayloadEncoding::kJson, PayloadEncoding::kJson}}},
              "独立并发闸门测试", {8, 1, 1024, 1024, 1024}
          )
        , m_index(index)
        , m_gate(std::move(gate))
    {
    }
    ExecutorOutcome Execute(const ExecutionRequest&, const PluginExecutionContext&) override
    {
        m_gate->Enter(m_index);
        return ExecutorOutcome::Succeeded("{}");
    }

private:
    std::size_t m_index;
    std::shared_ptr<ConcurrentExecutionGate> m_gate;
};

class IndependentConcurrencyTest : public UnifiedExecutionTest
{
};

TEST_F(IndependentConcurrencyTest, TwoFormalPluginsRunSixteenTasksAndQueueTheirNinthLocally)
{
    auto gate = std::make_shared<ConcurrentExecutionGate>();
    auto options = PlatformConfiguration();
    options.maxLiveSessions = 32;
    options.invocationTimeout = 15s;
    // 根结果预留独立于计算容量；本测试每个结果最多 1 KiB。
    options.results.maxFileSize = 1024;
    PlatformApp platform(options);
    auto firstOptions = HostConfiguration(options.rpcEndpoint, "first");
    firstOptions.maxRunning = 8;
    firstOptions.maxLiveSessions = 16;
    auto secondOptions = HostConfiguration(options.rpcEndpoint, "second");
    secondOptions.maxRunning = 8;
    secondOptions.maxLiveSessions = 16;
    const std::string firstId = "test.concurrent.first";
    const std::string secondId = "test.concurrent.second";
    PluginHostApp first(firstOptions, [=](std::string&) {
        return std::make_unique<ConcurrentExecutionPlugin>(firstId, 0, gate);
    });
    PluginHostApp second(secondOptions, [=](std::string&) {
        return std::make_unique<ConcurrentExecutionPlugin>(secondId, 1, gate);
    });
    std::vector<std::future<test::HttpCallResult>> replies;
    test::ScopeExit cleanup([&] {
        gate->Open();
        for (auto& reply : replies) {
            if (reply.valid()) {
                reply.wait();
            }
        }
        platform.Close();
        test::RequireTestDrain(second.Stop(), "独立并发第二插件");
        test::RequireTestDrain(first.Stop(), "独立并发第一插件");
        test::RequireTestDrain(platform.Stop(), "独立并发平台");
    });
    std::string error;
    ASSERT_TRUE(platform.Start(error)) << error;
    ASSERT_TRUE(first.Start(error)) << error;
    ASSERT_TRUE(second.Start(error)) << error;
    test::HttpClient discovery("127.0.0.1", options.httpPort);
    ASSERT_TRUE(WaitDiscovered(discovery, firstId));
    ASSERT_TRUE(WaitDiscovered(discovery, secondId));
    auto invoke = [port = options.httpPort](const std::string& plugin) {
        test::HttpClient http("127.0.0.1", port, 18000);
        return http.Request(
            brpc::HTTP_METHOD_POST, "/api/dcp/v4/plugins/" + plugin + "/calculate", "{}", "application/json"
        );
    };
    for (std::size_t index = 0; index < 8; ++index) {
        replies.push_back(std::async(std::launch::async, invoke, firstId));
        ASSERT_TRUE(gate->WaitEntered(0, index + 1));
        replies.push_back(std::async(std::launch::async, invoke, secondId));
        ASSERT_TRUE(gate->WaitEntered(1, index + 1));
    }
    ASSERT_TRUE(gate->WaitBothFull()) << "进入数：" << gate->Counts(0).first << ", " << gate->Counts(1).first;
    replies.push_back(std::async(std::launch::async, invoke, firstId));
    EXPECT_EQ(replies.back().wait_for(100ms), std::future_status::timeout);
    EXPECT_EQ(gate->Counts(0).first, 8U);
    EXPECT_EQ(gate->Counts(1).first, 8U);
    for (auto& reply : replies) {
        // 同时运行的算法已经由闸门证明；逐个回传以保留正式传输并发边界。
        gate->ReleaseOne();
        ASSERT_EQ(reply.wait_for(5s), std::future_status::ready);
        auto result = reply.get();
        ASSERT_TRUE(result.response) << result.transportError;
        EXPECT_EQ(result.response->statusCode, 200) << result.response->body;
    }
    EXPECT_EQ(gate->Counts(0), (std::pair<std::size_t, std::size_t>{9, 8}));
    EXPECT_EQ(gate->Counts(1), (std::pair<std::size_t, std::size_t>{8, 8}));
}

class BatchExecutionPlugin final : public Plugin
{
public:
    BatchExecutionPlugin(std::shared_ptr<std::atomic<bool>> unwound, std::shared_ptr<std::atomic<bool>> authorCaught)
        : Plugin(
              {{"test.unified.batch", "1.0.0"}, {{"calculate", PayloadEncoding::kJson, PayloadEncoding::kJson}}},
              "子调用故障收尾测试", {1, 2, 4096, 1024, 1024}
          )
        , m_unwound(std::move(unwound))
        , m_authorCaught(std::move(authorCaught))
    {
    }

    ExecutorOutcome Execute(const ExecutionRequest&, const PluginExecutionContext& context) override
    {
        test::ScopeExit reportUnwind([state = m_unwound] { state->store(true); });
        try {
            (void)context.ForPlugin("test.unified.child")
                .Call("double", std::vector<std::string>{"first", "pending"}, {2, CallFailurePolicy::kCollectAll});
        } catch (const std::exception&) {
            m_authorCaught->store(true);
            return ExecutorOutcome::Succeeded("执行中断意外进入作者恢复路径");
        }
        return ExecutorOutcome::Succeeded("unexpected");
    }

private:
    const std::shared_ptr<std::atomic<bool>> m_unwound;
    const std::shared_ptr<std::atomic<bool>> m_authorCaught;
};

class PendingChild final
{
public:
    void Retain(TaskDone done)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_done = std::move(done);
    }
    TaskDone Take()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return std::exchange(m_done, {});
    }

private:
    std::mutex m_mutex;
    TaskDone m_done;
};

TEST(UnifiedExecutionFaultTest, StopDuringLocalResumeWaitUsesBoundedCleanupAndPreservesContinuation)
{
    using execution_contract::ExecutionCode;

    {
        const auto directory = std::filesystem::temp_directory_path() / ("dcp-unified-fault-" + GenerateUuidV4());
        storage::FileStoreOptions fileOptions;
        fileOptions.directory = directory;
        fileOptions.minFreeSize = 0;
        auto files = std::make_shared<storage::FileStore>(fileOptions);
        auto activity = std::make_shared<RuntimeActivity>(1);
        RuntimeActivity::Lease competingActivity;
        std::atomic<int> dispatched{0};
        std::atomic<int> firstCancellations{0};
        std::atomic<int> pendingCancellations{0};
        auto unwound = std::make_shared<std::atomic<bool>>(false);
        auto authorCaught = std::make_shared<std::atomic<bool>>(false);
        auto cleanupActivity = std::make_shared<RuntimeActivity>(1);
        auto blockedCleanup = cleanupActivity->Acquire({});
        PendingChild pending;
        ExecutionRuntimeOptions options;
        dcp::plugin::test_fixture::ConfigureExecution(options, [&](auto& configuration) {
            configuration.execution.executionTimeout = 0ms;
        });
        dcp::plugin::test_fixture::ConfigureExecution(options, [&](auto& configuration) {
            configuration.execution.shutdownTimeout = 2s;
        });
        options.admission = std::make_shared<RuntimeAdmission>(4, 4096);
        options.activity = activity;
        options.children.files = files;
        options.children.cleanup = cleanupActivity;
        options.children.invokeTask = [&](TaskStreamChildRequest, payload::Payload, TaskPayloadReceiverFactory,
                                          TaskDone done) -> WorkflowCancellation {
            const auto index = dispatched.fetch_add(1);
            if (index == 0) {
                competingActivity = activity->Acquire({});
                done(TaskOutcome::Failed(ExecutionCode::kExecutionFailed, "第一项已完成，不包含继续执行事实"));
                return [&] { ++firstCancellations; };
            }
            pending.Retain(std::move(done));
            return [&] { ++pendingCancellations; };
        };
        ExecutionRuntime runtime(std::make_shared<BatchExecutionPlugin>(unwound, authorCaught), std::move(options));
        test::ScopeExit cleanup([&] {
            // 异步通信尾部最后释放，之后才能要求统一运行机制完成真实排空。
            blockedCleanup.Reset();
            competingActivity.Reset();
            runtime.RequestStop();
            const auto deadline = std::chrono::steady_clock::now() + 1s;
            do {
                (void)pending.Take();
                if (runtime.Snapshot().running == 0) {
                    break;
                }
                std::this_thread::sleep_for(1ms);
            } while (std::chrono::steady_clock::now() < deadline);
            (void)pending.Take();
            test::RequireTestDrain(runtime.WaitStopped(), "活动故障统一执行运行时");
            files.reset();
            std::filesystem::remove_all(directory);
        });
        PluginExecutionTask request{
            "request",
            {{"calculate", PayloadEncoding::kJson, PayloadEncoding::kJson}, 1024, 1024},
            payload::Payload("{}")
        };
        PluginExecutionBudget budget;
        budget.deadline = std::chrono::steady_clock::now() + 2s;
        budget.binding = execution_contract::ExecutionBinding{
            "parent", "root", "control-instance", "node-instance", "plugin-instance"
        };
        auto promise = std::make_shared<std::promise<ExecutorOutcome>>();
        auto result = promise->get_future();
        runtime.CalculateAsync(std::move(request), std::move(budget), [promise](ExecutorOutcome outcome) {
            promise->set_value(std::move(outcome));
        });
        const auto resumeDeadline = std::chrono::steady_clock::now() + 1s;
        while (runtime.Snapshot().resumeQueued == 0 && std::chrono::steady_clock::now() < resumeDeadline) {
            std::this_thread::sleep_for(1ms);
        }
        ASSERT_EQ(runtime.Snapshot().resumeQueued, 1U);
        runtime.RequestStop();
        // 逻辑停止可以先回包，但实际作者栈须等待清理额度才能展开。
        EXPECT_FALSE(unwound->load());
        blockedCleanup.Reset();
        ASSERT_EQ(result.wait_for(1s), std::future_status::ready);
        const auto outcome = result.get();
        EXPECT_FALSE(outcome.IsSucceeded());
        EXPECT_EQ(outcome.Code(), ExecutionCode::kUnavailable);
        EXPECT_TRUE(outcome.ExecutionMayContinue());
        const auto unwindDeadline = std::chrono::steady_clock::now() + 1s;
        while (!unwound->load() && std::chrono::steady_clock::now() < unwindDeadline) {
            std::this_thread::sleep_for(1ms);
        }
        EXPECT_TRUE(unwound->load());
        EXPECT_FALSE(authorCaught->load());
        EXPECT_EQ(dispatched.load(), 2);
        EXPECT_EQ(firstCancellations.load(), 1);
        EXPECT_EQ(pendingCancellations.load(), 1);
        EXPECT_EQ(runtime.Snapshot().resumeQueued, 0U);
        auto lateDone = pending.Take();
        ASSERT_TRUE(lateDone);
        // 父栈已经退出，迟到结果仍能安全落到已放弃的结果槽；通信捕获直到此处才释放。
        lateDone(TaskOutcome::Failed(ExecutionCode::kCancelled, "迟到的子调用终态"));
        lateDone = {};
        cleanup.Run();
    }
}

}  // namespace
}  // namespace dcp::plugin
