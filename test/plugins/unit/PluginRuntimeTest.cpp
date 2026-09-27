/**
 * @file PluginRuntimeTest.cpp
 * @brief Plugin 同步运行时测试
 */

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <future>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "plugins/Core/PluginRuntime.h"
#include "../../support/AsyncExecution.h"

namespace dcp::plugin {
namespace {

using execution_contract::ExecutionCode;
using execution_contract::ExecutionOutcome;

class FakeExecutor final : public PluginExecutor
{
public:
    FakeExecutor()
    {
        m_identity.key = {PluginType::kModel, "acoustic", 12};
        m_identity.name = "Bellhop 声场模型";
    }

    const PluginIdentity& Identity() const noexcept override { return m_identity; }

    PluginExecuteResult Execute(std::string_view payloadJson) override
    {
        ++m_calls;
        {
            std::unique_lock<std::mutex> lock(m_mutex);
            m_entered = true;
            m_condition.notify_all();
            m_condition.wait(lock, [this]() { return !m_blocked; });
        }
        if (m_throw) {
            throw std::runtime_error("模拟执行异常");
        }
        if (m_fail) {
            return {false, {}, "模拟执行失败"};
        }
        return {true, m_arrayResult ? "[]" : R"({"echo":)" + std::string(payloadJson) + "}", {}};
    }

    void Block()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_blocked = true;
        m_entered = false;
    }

    bool WaitEntered()
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        return m_condition.wait_for(lock, std::chrono::seconds(1), [this]() { return m_entered; });
    }

    void Release()
    {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_blocked = false;
        }
        m_condition.notify_all();
    }

    bool m_fail = false;
    bool m_throw = false;
    bool m_arrayResult = false;
    std::atomic<int> m_calls{0};

private:
    PluginIdentity m_identity;
    std::mutex m_mutex;
    std::condition_variable m_condition;
    bool m_blocked = false;
    bool m_entered = false;
};

PluginRuntimeOptions MakeOptions(std::size_t maxRunning = 1, std::size_t maxQueued = 1,
                                 std::chrono::milliseconds executionTimeout = std::chrono::milliseconds(120000))
{
    PluginRuntimeOptions options;
    options.instanceId = "plugin-instance";
    options.maxRunning = maxRunning;
    options.maxQueued = maxQueued;
    options.maxPayloadBytes = 64;
    options.maxResultBytes = 128;
    options.executionTimeout = executionTimeout;
    return options;
}

TEST(PluginRuntimeTest, ExecutesValidJsonObject)
{
    auto executor = std::make_unique<FakeExecutor>();
    auto* observer = executor.get();
    PluginRuntime runtime(std::move(executor), MakeOptions(1, 1, std::chrono::milliseconds::zero()));

    const auto result = test::Calculate(runtime, R"({"input":1})");
    EXPECT_EQ(ExecutionCode::kSucceeded, result.Code());
    EXPECT_EQ(R"({"echo":{"input":1}})", result.ResultJson());
    EXPECT_EQ(1, observer->m_calls.load());
    EXPECT_EQ("plugin-instance", runtime.InstanceId());
    EXPECT_EQ(12, runtime.Identity().key.id);
}

TEST(PluginRuntimeTest, ExecutionKeepsInputAfterCallerChangesBuffer)
{
    auto executor = std::make_unique<FakeExecutor>();
    auto* observer = executor.get();
    observer->Block();
    PluginRuntime runtime(std::move(executor), MakeOptions());
    std::string input = R"({"value":"original"})";
    ExecutionOutcome result = ExecutionOutcome::Failed(ExecutionCode::kInternal, "尚未执行");
    std::thread caller([&]() { result = test::Calculate(runtime, input); });
    const bool entered = observer->WaitEntered();
    if (entered) {
        input = R"({"value":"modified"})";
    }
    observer->Release();
    caller.join();

    ASSERT_TRUE(entered);
    EXPECT_EQ(ExecutionCode::kSucceeded, result.Code());
    EXPECT_EQ(R"({"echo":{"value":"original"}})", result.ResultJson());
}

TEST(PluginRuntimeTest, RejectsInvalidOrOversizedInput)
{
    PluginRuntime runtime(std::make_unique<FakeExecutor>(), MakeOptions());
    EXPECT_EQ(ExecutionCode::kInvalidArgument, test::Calculate(runtime, "[]").Code());
    EXPECT_EQ(ExecutionCode::kInvalidArgument, test::Calculate(runtime, "invalid").Code());
    EXPECT_EQ(ExecutionCode::kInvalidArgument, test::Calculate(runtime, std::string(65, 'x')).Code());
}

TEST(PluginRuntimeTest, MapsExecutorFailureExceptionAndForwardsSuccessResult)
{
    auto executor = std::make_unique<FakeExecutor>();
    auto* observer = executor.get();
    PluginRuntime runtime(std::move(executor), MakeOptions());
    observer->m_fail = true;
    EXPECT_EQ(ExecutionCode::kExecutionFailed, test::Calculate(runtime, "{}").Code());
    observer->m_fail = false;
    observer->m_throw = true;
    EXPECT_EQ(ExecutionCode::kExecutionFailed, test::Calculate(runtime, "{}").Code());
    observer->m_throw = false;
    observer->m_arrayResult = true;
    const auto forwarded = test::Calculate(runtime, "{}");
    EXPECT_EQ(ExecutionCode::kSucceeded, forwarded.Code());
    EXPECT_EQ("[]", forwarded.ResultJson());
}

TEST(PluginRuntimeTest, CapacityRejectsWhenNoQueueSlotRemains)
{
    auto executor = std::make_unique<FakeExecutor>();
    auto* observer = executor.get();
    observer->Block();
    PluginRuntime runtime(std::move(executor), MakeOptions(1, 0));
    ExecutionOutcome first = ExecutionOutcome::Failed(ExecutionCode::kInternal, "尚未执行");
    std::thread caller([&]() { first = test::Calculate(runtime, "{}"); });
    ASSERT_TRUE(observer->WaitEntered());

    EXPECT_EQ(ExecutionCode::kUnavailable, test::Calculate(runtime, "{}").Code());
    observer->Release();
    caller.join();
    EXPECT_EQ(ExecutionCode::kSucceeded, first.Code());
}

TEST(PluginRuntimeTest, StopWaitsForActiveExecutionAndRejectsNewWork)
{
    auto executor = std::make_unique<FakeExecutor>();
    auto* observer = executor.get();
    observer->Block();
    PluginRuntime runtime(std::move(executor), MakeOptions());
    std::thread caller([&]() { test::Calculate(runtime, "{}"); });
    ASSERT_TRUE(observer->WaitEntered());
    std::atomic<bool> stopped{false};
    std::thread stopper([&]() {
        runtime.Stop();
        stopped.store(true, std::memory_order_release);
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    EXPECT_FALSE(stopped.load(std::memory_order_acquire));
    EXPECT_EQ(ExecutionCode::kUnavailable, test::Calculate(runtime, "{}").Code());
    observer->Release();
    caller.join();
    stopper.join();
    EXPECT_TRUE(stopped.load(std::memory_order_acquire));
}

TEST(PluginRuntimeTest, ExecutionTimeoutFaultsPermanentlyWithoutReleasingActualSlot)
{
    auto executor = std::make_unique<FakeExecutor>();
    auto* observer = executor.get();
    observer->Block();
    PluginRuntime runtime(std::move(executor), MakeOptions(1, 0, std::chrono::milliseconds(100)));

    // 首个请求进入执行器后被阻塞，看门狗 100ms 内快速返回失败并放弃执行线程
    ExecutionOutcome first = ExecutionOutcome::Failed(ExecutionCode::kInternal, "尚未执行");
    std::thread caller([&]() { first = test::Calculate(runtime, "{}"); });
    ASSERT_TRUE(observer->WaitEntered());
    caller.join();
    EXPECT_EQ(ExecutionCode::kTimeout, first.Code());
    EXPECT_NE(first.Message().find("执行超时"), std::string::npos);

    // 旧算法尚未结束时拒绝后续计算，实际槽位不得被复用。
    const auto second = test::Calculate(runtime, "{}");
    EXPECT_EQ(ExecutionCode::kUnavailable, second.Code());
    EXPECT_EQ(1, observer->m_calls.load());
    EXPECT_EQ(PluginRuntimeState::kFaulted, runtime.State());

    observer->Release();
    // 算法结束后仍不恢复接纳。
    EXPECT_EQ(ExecutionCode::kUnavailable, test::Calculate(runtime, "{}").Code());
    runtime.Stop();
}

TEST(PluginRuntimeTest, FaultWakesAllQueuedRequestsAndKeepsMultiSlotPeakBounded)
{
    auto executor = std::make_unique<FakeExecutor>();
    auto* observer = executor.get();
    observer->Block();
    auto options = MakeOptions(2, 16, std::chrono::milliseconds(150));
    const auto shutdown = options.shutdown;
    PluginRuntime runtime(std::move(executor), options);
    std::vector<std::future<ExecutionOutcome>> callers;
    for (int index = 0; index < 12; ++index) {
        callers.push_back(std::async(std::launch::async, [&] { return test::Calculate(runtime, "{}"); }));
    }
    EXPECT_TRUE(observer->WaitEntered());
    for (auto& caller : callers) {
        EXPECT_EQ(std::future_status::ready, caller.wait_for(std::chrono::seconds(1)));
        EXPECT_NE(ExecutionCode::kSucceeded, caller.get().Code());
    }
    EXPECT_LE(observer->m_calls.load(), 2);
    EXPECT_TRUE(shutdown->Faulted());
    EXPECT_EQ(PluginRuntimeState::kFaulted, runtime.State());
    observer->Release();
    runtime.Stop();
    EXPECT_EQ(PluginRuntimeState::kStopped, runtime.State());
}

TEST(PluginRuntimeTest, DisabledWatchdogStillReleasesHandlersOnStopAndKeepsExecutorAlive)
{
    auto executor = std::make_unique<FakeExecutor>();
    auto* observer = executor.get();
    observer->Block();
    auto options = MakeOptions(1, 8, std::chrono::milliseconds(0));
    options.shutdownTimeout = std::chrono::milliseconds(50);
    const auto shutdown = options.shutdown;
    PluginRuntime runtime(std::move(executor), options);
    auto caller = std::async(std::launch::async, [&] { return test::Calculate(runtime, "{}"); });
    EXPECT_TRUE(observer->WaitEntered());
    runtime.RequestStop();
    const auto deadline = shutdown->Deadline();
    runtime.RequestStop();
    EXPECT_EQ(deadline, shutdown->Deadline());
    EXPECT_EQ(std::future_status::ready, caller.wait_for(std::chrono::seconds(1)));
    EXPECT_EQ(ExecutionCode::kUnavailable, caller.get().Code());
    EXPECT_FALSE(runtime.WaitStopped());
    EXPECT_EQ(1, observer->m_calls.load());
    observer->Release();
    // 截止时间已过仍可再次观察实际执行收敛；重复 Stop 不刷新期限。
    for (int attempt = 0; attempt < 100 && !runtime.WaitStopped(); ++attempt) {
        std::this_thread::yield();
    }
    EXPECT_EQ(deadline, shutdown->Deadline());
}

TEST(PluginRuntimeTest, CompletionAndTimeoutRaceNeverRestartsFaultedRuntime)
{
    for (int attempt = 0; attempt < 30; ++attempt) {
        auto executor = std::make_unique<FakeExecutor>();
        auto* observer = executor.get();
        PluginRuntime runtime(std::move(executor), MakeOptions(1, 0, std::chrono::milliseconds(1)));
        const auto result = test::Calculate(runtime, "{}");
        if (result.Code() == ExecutionCode::kSucceeded) {
            EXPECT_EQ(1, observer->m_calls.load());
        } else {
            EXPECT_EQ(PluginRuntimeState::kFaulted, runtime.State());
            EXPECT_EQ(ExecutionCode::kUnavailable, test::Calculate(runtime, "{}").Code());
        }
        runtime.Stop();
        EXPECT_EQ(PluginRuntimeState::kStopped, runtime.State());
    }
}

TEST(PluginRuntimeTest, AsyncQueueReturnsBeforeExecutionAndKeepsCapacityBounded)
{
    auto executor = std::make_unique<FakeExecutor>();
    auto* observer = executor.get();
    observer->Block();
    PluginRuntime runtime(std::move(executor), MakeOptions(1, 1));
    auto first = test::StartCalculate(runtime, "{}");
    ASSERT_TRUE(observer->WaitEntered());
    auto queued = test::StartCalculate(runtime, "{}");
    auto rejected = test::StartCalculate(runtime, "{}");
    EXPECT_EQ(std::future_status::timeout, first.wait_for(std::chrono::milliseconds(0)));
    EXPECT_EQ(std::future_status::timeout, queued.wait_for(std::chrono::milliseconds(0)));
    EXPECT_EQ(ExecutionCode::kUnavailable, rejected.get().Code());
    observer->Release();
    EXPECT_TRUE(first.get().IsSucceeded());
    EXPECT_TRUE(queued.get().IsSucceeded());
    runtime.Stop();
    EXPECT_EQ(2, observer->m_calls.load());
}

TEST(PluginRuntimeTest, StopWaitsForCompletionTail)
{
    PluginRuntime runtime(std::make_unique<FakeExecutor>(), MakeOptions());
    std::promise<void> entered;
    std::promise<void> release;
    auto released = release.get_future().share();
    runtime.CalculateAsync("{}", [&](ExecutionOutcome) {
        entered.set_value();
        released.wait();
    });
    entered.get_future().wait();
    runtime.RequestStop();
    auto stopped = std::async(std::launch::async, [&] { return runtime.WaitStopped(); });
    EXPECT_EQ(std::future_status::timeout, stopped.wait_for(std::chrono::milliseconds(20)));
    release.set_value();
    EXPECT_TRUE(stopped.get());
}

TEST(PluginRuntimeTest, RejectsZeroRunningLimit)
{
    EXPECT_THROW(PluginRuntime(std::make_unique<FakeExecutor>(), MakeOptions(0)), std::invalid_argument);
}

class ResultExecutor final : public PluginExecutor
{
public:
    const PluginIdentity& Identity() const noexcept override { return m_identity; }
    PluginExecuteResult Execute(std::string_view) override { return result; }
    PluginExecuteResult result;

private:
    PluginIdentity m_identity;
};

TEST(PluginRuntimeTest, PreservesResultLimitsAndFailureDiagnostics)
{
    auto executor = std::make_unique<ResultExecutor>();
    auto* observer = executor.get();
    auto options = MakeOptions();
    options.maxResultBytes = 64;
    PluginRuntime runtime(std::move(executor), options);
    for (const auto& result : {std::string("{}"), std::string("[]"), std::string(""), std::string("x")}) {
        observer->result = {true, result, {}};
        EXPECT_EQ(result, test::Calculate(runtime, "{}").ResultJson());
    }
    observer->result = {true, std::string(65, 'x'), {}};
    EXPECT_EQ(ExecutionCode::kExecutionFailed, test::Calculate(runtime, "{}").Code());
    observer->result = {false, R"({"converged":false})", "计算失败"};
    EXPECT_EQ(R"({"converged":false})", test::Calculate(runtime, "{}").ResultJson());
    for (const auto& result : {std::string("not-json"), std::string(65, 'x')}) {
        observer->result = {false, result, "计算失败"};
        const auto outcome = test::Calculate(runtime, "{}");
        EXPECT_TRUE(outcome.ResultJson().empty());
        EXPECT_EQ("计算失败", outcome.Message());
    }
}

}  // namespace
}  // namespace dcp::plugin
