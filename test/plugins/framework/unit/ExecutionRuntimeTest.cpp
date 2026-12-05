/**
 * @file ExecutionRuntimeTest.cpp
 * @brief Plugin 同步运行时测试
 */

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <filesystem>
#include <future>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest-spi.h>
#include <gtest/gtest.h>
#include <unistd.h>

#include "../AbiTestFixture.h"
#include "../PluginTestFixture.h"
#include "infra/identity/Uuid.h"
#include "plugins/framework/execution/ExecutionRuntime.h"
#include "plugins/framework/execution/ExecutionTracker.h"
#include "plugins/framework/execution/ExecutorResultPolicy.h"
#include "plugins/framework/execution/RuntimeAdmission.h"
#include "support/AsyncExecution.h"
#include "support/PluginRequest.h"
#include "support/ScopeExit.h"

namespace dcp::plugin {
using dcp::execution_contract::ExecutionFailure;
using ExecutionSuccess = dcp::plugin::ExecutorSuccess;
namespace {
using execution_contract::ExecutionCode;
using ExecutionOutcome = dcp::plugin::ExecutorOutcome;

class FakeExecutor final
{
public:
    int32_t Execute(const dcp_plugin_call& call, dcp_plugin_buffer& output)
    {
        ++calls;
        {
            std::unique_lock<std::mutex> lock(m_mutex);
            m_entered = true;
            m_condition.notify_all();
            m_condition.wait(lock, [this]() { return !m_blocked; });
        }
        if (throwOnExecute) {
            throw std::runtime_error("模拟执行异常");
        }
        if (fail) {
            call.emit(call.user, DCP_PLUGIN_MESSAGE, Borrow("模拟执行失败"));
            return DCP_PLUGIN_FAILED;
        }
        return test_fixture::ReturnBytes(
            output, arrayResult ? "[]" : R"({"echo":)" + std::string(View(call.input)) + "}"
        );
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

    bool fail = false;
    bool throwOnExecute = false;
    bool arrayResult = false;
    std::atomic<int> calls{0};

private:
    std::mutex m_mutex;
    std::condition_variable m_condition;
    bool m_blocked = false;
    bool m_entered = false;
};

std::shared_ptr<AbiPlugin> RuntimeAbi(std::shared_ptr<FakeExecutor> executor = std::make_shared<FakeExecutor>())
{
    return test_fixture::MakeAbiPlugin(
        test::TestDescriptor(),
        [executor = std::move(executor)](auto& call, auto& output) { return executor->Execute(call, output); }
    );
}

/** @brief 显式建立本次测试任务的完整操作，不依赖机制中的操作目录或默认额度。 */
PluginExecutionTask PreparedTask(
    ExecutionRequest request, std::size_t maxInputBytes = 64, std::size_t maxResultBytes = 128
)
{
    EnabledOperation operation{
        {std::move(request.operation), PayloadEncoding::kProtobuf, PayloadEncoding::kProtobuf},
        maxInputBytes,
        maxResultBytes
    };
    return {std::move(request.requestId), std::move(operation), dcp::payload::Payload(request.Input())};
}

ExecutionRuntimeOptions MakeOptions(
    std::size_t maxRunning = 1, std::size_t maxQueued = 1,
    std::chrono::milliseconds executionTimeout = std::chrono::milliseconds(120000)
)
{
    ExecutionRuntimeOptions options;
    dcp::plugin::test_fixture::ConfigureExecution(options, [&](auto& configuration) {
        configuration.instanceId = "plugin-instance";
        configuration.execution.author.maxActiveExecutions = maxRunning;
        configuration.execution.maxQueuedTasks = maxQueued;
        configuration.execution.executionTimeout = executionTimeout;
    });
    options.admission = std::make_shared<RuntimeAdmission>(
        maxRunning + maxQueued, maxRunning * 64 + options.configuration->execution.maxQueuedInputBytes
    );
    return options;
}

std::future<ExecutionOutcome> StartCalculate(
    ExecutionRuntime& runtime, std::string data, std::size_t maxResultBytes = 128
)
{
    return test::StartCalculate(runtime, PreparedTask(test::MakePluginRequest(std::move(data)), 64, maxResultBytes));
}

ExecutionOutcome Calculate(ExecutionRuntime& runtime, std::string data, std::size_t maxResultBytes = 128)
{
    auto result = StartCalculate(runtime, std::move(data), maxResultBytes);
    if (result.wait_for(std::chrono::seconds(2)) != std::future_status::ready) {
        ADD_FAILURE() << "ExecutionRuntime没有在测试期限内交付完成通知";
        runtime.RequestStop();
        return ExecutionOutcome::Failed(ExecutionCode::kTimeout, "计算测试等待结果超时", {}, {}, true);
    }
    return result.get();
}

TEST(ExecutionRuntimeTest, AbiReturnsInputCreditBeforeExecutionEndsAndReleasesDiscardedOutput)
{
    using namespace std::chrono_literals;
    std::promise<void> releasedInput;
    std::promise<void> resume;
    auto resumed = resume.get_future().share();
    std::atomic<int> releasedResults{0};
    auto abi = test_fixture::MakeAbiPlugin(test::TestDescriptor(), [&](auto& call, auto& output) {
        call.release_input(call.user);
        releasedInput.set_value();
        resumed.wait();
        output = {Borrow("late"), &releasedResults, [](void* owner) { ++*static_cast<std::atomic<int>*>(owner); }};
        return DCP_PLUGIN_OK;
    });
    ExecutionRuntime runtime(std::move(abi), MakeOptions());
    test::ScopeExit allowReturn([&] { resume.set_value(); });
    auto result = StartCalculate(runtime, "{}");
    ASSERT_EQ(releasedInput.get_future().wait_for(1s), std::future_status::ready);
    EXPECT_EQ(runtime.Snapshot().inputSize, 0U);
    EXPECT_EQ(runtime.Snapshot().running, 1U);
    runtime.RequestStop();
    ASSERT_EQ(result.wait_for(1s), std::future_status::ready);
    EXPECT_EQ(result.get().Code(), ExecutionCode::kStopping);
    EXPECT_EQ(releasedResults.load(), 0);
    allowReturn.Run();
    EXPECT_TRUE(runtime.WaitStopped());
    EXPECT_EQ(releasedResults.load(), 1);
}

TEST(ExecutionRuntimeTest, EachInputEntryRejectsMissingCompletionBeforeAdmission)
{
    auto executor = std::make_shared<FakeExecutor>();
    auto* observer = executor.get();
    ExecutionRuntime runtime(RuntimeAbi(std::move(executor)), MakeOptions());
    EXPECT_THROW(runtime.CalculateAsync(PreparedTask(test::MakePluginRequest("{}")), {}), std::invalid_argument);
    EXPECT_THROW(
        runtime.CalculateAsync(PreparedTask(test::MakePluginRequest("{}")), PluginExecutionBudget{}, {}),
        std::invalid_argument
    );
    EXPECT_EQ(observer->calls.load(), 0);
    EXPECT_EQ(runtime.Snapshot().running, 0U);
}

TEST(ExecutionRuntimeTest, CancelledNonCooperatingExecutionRetainsSlotAndExitLease)
{
    auto executor = std::make_shared<FakeExecutor>();
    auto* observer = executor.get();
    observer->Block();
    ExecutionRuntime runtime(RuntimeAbi(std::move(executor)), MakeOptions(1, 1, std::chrono::milliseconds::zero()));
    auto tracker = std::make_shared<ExecutionTracker>();
    const std::string taskId{"root"};
    auto request = PreparedTask(test::MakePluginRequest("{}"));
    PluginExecutionBudget budget;
    budget.executionLease = tracker->Admit(taskId);
    budget.stopRequested = [tracker, taskId] {
        const auto state = tracker->Find(taskId);
        return !state || state->stopReason.has_value();
    };
    std::promise<ExecutionOutcome> completed;
    auto future = completed.get_future();
    runtime.CalculateAsync(std::move(request), std::move(budget), [&completed](ExecutionOutcome value) {
        completed.set_value(std::move(value));
    });
    const bool entered = observer->WaitEntered();
    if (!entered) {
        observer->Release();
    }
    ASSERT_TRUE(entered);
    EXPECT_TRUE(tracker->Cancel(taskId, ExecutionCode::kCancelled));
    EXPECT_TRUE(runtime.Cancel(taskId, ExecutionCode::kCancelled));
    const auto ready = future.wait_for(std::chrono::seconds(1));
    if (ready != std::future_status::ready) {
        observer->Release();
    }
    ASSERT_EQ(ready, std::future_status::ready);
    EXPECT_EQ(future.get().Code(), ExecutionCode::kCancelled);
    const auto held = tracker->Find(taskId);
    EXPECT_TRUE(held.has_value());
    if (held) {
        EXPECT_EQ(held->phase, execution_contract::ExecutionPhase::kAccepted);
    }
    EXPECT_EQ(runtime.Snapshot().running, 1U);
    observer->Release();
    runtime.RequestStop();
    EXPECT_TRUE(runtime.WaitStopped());
    const auto exited = tracker->Find(taskId);
    if (!exited) {
        FAIL() << "缺少准确退出状态";
        return;
    }
    EXPECT_EQ(exited->phase, execution_contract::ExecutionPhase::kDrained);
    // 运行机制只报告实际退出，最终结果由统一 PluginRuntime 提交。
    EXPECT_FALSE(exited->terminalCode);
}

TEST(ExecutionRuntimeDeathTest, ThrowingStopQueryReturnsFailureWithoutTerminatingOrLeakingActivity)
{
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    ASSERT_EXIT(
        {
            auto gate = std::make_shared<RuntimeActivity>(1);
            auto options = MakeOptions(1, 1, std::chrono::milliseconds::zero());
            options.activity = gate;
            auto executor = std::make_shared<FakeExecutor>();
            auto* observer = executor.get();
            ExecutionRuntime runtime(RuntimeAbi(std::move(executor)), options);
            std::atomic<int> completions{0};
            for (const bool standardError : {true, false}) {
                auto promise = std::make_shared<std::promise<ExecutionOutcome>>();
                auto result = promise->get_future();
                PluginExecutionBudget budget;
                budget.stopRequested = [standardError]() -> bool {
                    if (standardError) {
                        throw std::runtime_error("停止查询异常");
                    }
                    throw 17;
                };
                runtime.CalculateAsync(
                    PreparedTask(test::MakePluginRequest("{}")), budget,
                    [promise, &completions](ExecutionOutcome outcome) {
                        ++completions;
                        promise->set_value(std::move(outcome));
                    }
                );
                if (result.wait_for(std::chrono::seconds(2)) != std::future_status::ready ||
                    result.get().Code() != ExecutionCode::kExecutionFailed) {
                    std::_Exit(11);
                }
            }
            if (!Calculate(runtime, "{}").IsSucceeded() || observer->calls != 1 || completions != 2) {
                std::_Exit(12);
            }
            runtime.Stop();
            if (gate->Active() != 0 || runtime.Snapshot().running != 0 || runtime.Snapshot().queued != 0) {
                std::_Exit(13);
            }
            std::_Exit(0);
        },
        ::testing::ExitedWithCode(0), ""
    );
}

void AbortAssertionWhileComputeIsBlocked()
{
    auto executor = std::make_shared<FakeExecutor>();
    auto* observer = executor.get();
    observer->Block();
    ExecutionRuntime runtime(RuntimeAbi(std::move(executor)), MakeOptions(1, 0));
    auto promise = std::make_shared<std::promise<void>>();
    auto returned = promise->get_future();
    std::thread caller([&] {
        Calculate(runtime, "{}");
        promise->set_value();
    });
    test::ScopeExit cleanup([&] {
        observer->Release();
        runtime.RequestStop();
        test::RequireTestDrain(runtime.WaitStopped(), "故意失败用例的实际计算");
        test::RequireTestDrain(
            returned.wait_for(std::chrono::seconds(1)) == std::future_status::ready, "故意失败用例的调用线程"
        );
        caller.join();
        EXPECT_EQ(runtime.Snapshot().running, 0U);
        EXPECT_EQ(runtime.Snapshot().queued, 0U);
    });
    ASSERT_TRUE(observer->WaitEntered());
    FAIL() << "故意中断已启动计算的测试主体";
}

TEST(ExecutionRuntimeTest, FatalAssertionReleasesTheAlgorithmAndJoinsItsRealCaller)
{
    EXPECT_FATAL_FAILURE(AbortAssertionWhileComputeIsBlocked(), "故意中断已启动计算");
}

TEST(ExecutionRuntimeTest, ExecutesValidJsonObject)
{
    auto executor = std::make_shared<FakeExecutor>();
    auto* observer = executor.get();
    ExecutionRuntime runtime(RuntimeAbi(std::move(executor)), MakeOptions(1, 1, std::chrono::milliseconds::zero()));

    const auto result = Calculate(runtime, R"({"input":1})");
    EXPECT_EQ(ExecutionCode::kSucceeded, result.Code());
    EXPECT_EQ(R"({"echo":{"input":1}})", std::get<ExecutionSuccess>(result.value).result);
    EXPECT_EQ(1, observer->calls.load());
    EXPECT_EQ("plugin-instance", runtime.InstanceId());
}

TEST(ExecutionRuntimeTest, ExecutionKeepsInputAfterCallerChangesBuffer)
{
    auto executor = std::make_shared<FakeExecutor>();
    auto* observer = executor.get();
    observer->Block();
    ExecutionRuntime runtime(RuntimeAbi(std::move(executor)), MakeOptions());
    std::string input = R"({"value":"original"})";
    ExecutionOutcome result = ExecutionOutcome::Failed(ExecutionCode::kInternal, "尚未执行");
    std::thread caller([&]() { result = Calculate(runtime, input); });
    const bool entered = observer->WaitEntered();
    if (entered) {
        input = R"({"value":"modified"})";
    }
    observer->Release();
    caller.join();

    ASSERT_TRUE(entered);
    EXPECT_EQ(ExecutionCode::kSucceeded, result.Code());
    EXPECT_EQ(R"({"echo":{"value":"original"}})", std::get<ExecutionSuccess>(result.value).result);
}

TEST(ExecutionRuntimeTest, ForwardsOpaqueInputAndRejectsOversizedInput)
{
    ExecutionRuntime runtime(RuntimeAbi(), MakeOptions());
    EXPECT_EQ(ExecutionCode::kSucceeded, Calculate(runtime, "[]").Code());
    EXPECT_EQ(ExecutionCode::kSucceeded, Calculate(runtime, "invalid").Code());
    const std::string binary("A\0\xffZ", 4);
    EXPECT_EQ(R"({"echo":)" + binary + "}", std::get<ExecutionSuccess>(Calculate(runtime, binary).value).result);
    EXPECT_EQ(ExecutionCode::kInvalidArgument, Calculate(runtime, std::string(65, 'x')).Code());
}

TEST(ExecutionRuntimeTest, MapsExecutorFailureExceptionAndForwardsSuccessResult)
{
    auto executor = std::make_shared<FakeExecutor>();
    auto* observer = executor.get();
    ExecutionRuntime runtime(RuntimeAbi(std::move(executor)), MakeOptions());
    observer->fail = true;
    EXPECT_EQ(ExecutionCode::kExecutionFailed, Calculate(runtime, "{}").Code());
    observer->fail = false;
    observer->throwOnExecute = true;
    EXPECT_EQ(ExecutionCode::kExecutionFailed, Calculate(runtime, "{}").Code());
    observer->throwOnExecute = false;
    observer->arrayResult = true;
    const auto forwarded = Calculate(runtime, "{}");
    EXPECT_EQ(ExecutionCode::kSucceeded, forwarded.Code());
    EXPECT_EQ("[]", std::get<ExecutionSuccess>(forwarded.value).result);
}

TEST(ExecutionRuntimeTest, CapacityRejectsWhenNoQueueSlotRemains)
{
    auto executor = std::make_shared<FakeExecutor>();
    auto* observer = executor.get();
    observer->Block();
    ExecutionRuntime runtime(RuntimeAbi(std::move(executor)), MakeOptions(1, 0));
    ExecutionOutcome first = ExecutionOutcome::Failed(ExecutionCode::kInternal, "尚未执行");
    std::thread caller([&]() { first = Calculate(runtime, "{}"); });
    test::ScopeExit cleanup([&] {
        observer->Release();
        runtime.RequestStop();
        test::RequireTestDrain(runtime.WaitStopped(), "ExecutionRuntime 算法/完成尾部");
        if (caller.joinable()) {
            caller.join();
        }
    });
    ASSERT_TRUE(observer->WaitEntered());

    EXPECT_EQ(ExecutionCode::kUnavailable, Calculate(runtime, "{}").Code());
    observer->Release();
    caller.join();
    EXPECT_EQ(ExecutionCode::kSucceeded, first.Code());
}

TEST(ExecutionRuntimeTest, StopWaitsForActiveExecutionAndRejectsNewWork)
{
    auto executor = std::make_shared<FakeExecutor>();
    auto* observer = executor.get();
    observer->Block();
    ExecutionRuntime runtime(RuntimeAbi(std::move(executor)), MakeOptions());
    std::thread caller([&]() { Calculate(runtime, "{}"); });
    test::ScopeExit callerCleanup([&] {
        observer->Release();
        runtime.RequestStop();
        test::RequireTestDrain(runtime.WaitStopped(), "ExecutionRuntime 停止及调用尾部");
        if (caller.joinable()) {
            caller.join();
        }
    });
    ASSERT_TRUE(observer->WaitEntered());
    std::atomic<bool> stopped{false};
    std::thread stopper([&]() {
        runtime.Stop();
        stopped.store(true, std::memory_order_release);
    });
    test::ScopeExit stopCleanup([&] {
        callerCleanup.Run();
        if (stopper.joinable()) {
            stopper.join();
        }
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    EXPECT_FALSE(stopped.load(std::memory_order_acquire));
    EXPECT_EQ(ExecutionCode::kUnavailable, Calculate(runtime, "{}").Code());
    observer->Release();
    caller.join();
    stopper.join();
    EXPECT_TRUE(stopped.load(std::memory_order_acquire));
}

TEST(ExecutionRuntimeTest, StoppingCannotDeliverLateSuccessWhileQueuedCallbackDrains)
{
    using namespace std::chrono_literals;
    auto executor = std::make_shared<FakeExecutor>();
    auto* observer = executor.get();
    observer->Block();
    ExecutionRuntime runtime(RuntimeAbi(std::move(executor)), MakeOptions(1, 1, 500ms));
    PluginExecutionBudget budget;
    budget.deadline = std::chrono::steady_clock::now() + 500ms;
    std::promise<ExecutionOutcome> completed;
    auto result = completed.get_future();
    runtime.CalculateAsync(PreparedTask(test::MakePluginRequest("running")), budget, [&](ExecutionOutcome outcome) {
        completed.set_value(std::move(outcome));
    });
    const bool executing = observer->WaitEntered();
    if (!executing) {
        observer->Release();
    }
    ASSERT_TRUE(executing);
    std::promise<void> queuedCallback;
    std::promise<void> releaseCallback;
    auto release = releaseCallback.get_future().share();
    runtime.CalculateAsync(PreparedTask(test::MakePluginRequest("queued")), [&](ExecutionOutcome outcome) {
        EXPECT_EQ(outcome.Code(), ExecutionCode::kStopping);
        queuedCallback.set_value();
        release.wait();
    });
    auto stopping = std::async(std::launch::async, [&] { runtime.RequestStop(); });
    const auto draining = queuedCallback.get_future().wait_for(2s);
    if (draining != std::future_status::ready) {
        observer->Release();
        releaseCallback.set_value();
        stopping.get();
    }
    ASSERT_EQ(draining, std::future_status::ready);
    // Stop 的通知不受排队回调阻塞；已经取得停止完成权后不再改为迟到的成功。
    std::this_thread::sleep_for(600ms);
    observer->Release();
    const auto returned = result.wait_for(2s);
    releaseCallback.set_value();
    stopping.get();
    ASSERT_EQ(returned, std::future_status::ready);
    EXPECT_EQ(result.get().Code(), ExecutionCode::kStopping);
    EXPECT_TRUE(runtime.WaitStopped());
}

TEST(ExecutionRuntimeTest, ExecutionTimeoutFaultsPermanentlyWithoutReleasingActualSlot)
{
    auto executor = std::make_shared<FakeExecutor>();
    auto* observer = executor.get();
    observer->Block();
    ExecutionRuntime runtime(RuntimeAbi(std::move(executor)), MakeOptions(1, 0, std::chrono::milliseconds(100)));

    // 首个请求进入执行器后被阻塞，看门狗 100ms 内快速返回失败并放弃执行线程
    ExecutionOutcome first = ExecutionOutcome::Failed(ExecutionCode::kInternal, "尚未执行");
    std::thread caller([&]() { first = Calculate(runtime, "{}"); });
    test::ScopeExit cleanup([&] {
        observer->Release();
        runtime.RequestStop();
        test::RequireTestDrain(runtime.WaitStopped(), "ExecutionRuntime 算法/完成尾部");
        if (caller.joinable()) {
            caller.join();
        }
    });
    ASSERT_TRUE(observer->WaitEntered());
    caller.join();
    EXPECT_EQ(ExecutionCode::kTimeout, first.Code());
    EXPECT_TRUE(first.ExecutionMayContinue());
    EXPECT_NE(first.message.find("执行超时"), std::string::npos);

    // 旧算法尚未结束时拒绝后续计算，实际槽位不得被复用。
    const auto second = Calculate(runtime, "{}");
    EXPECT_EQ(ExecutionCode::kUnavailable, second.Code());
    EXPECT_EQ(1, observer->calls.load());
    EXPECT_EQ(ExecutionRuntimeState::kFaulted, runtime.State());

    observer->Release();
    // 算法结束后仍不恢复接纳。
    EXPECT_EQ(ExecutionCode::kUnavailable, Calculate(runtime, "{}").Code());
    runtime.Stop();
}

TEST(ExecutionRuntimeTest, FaultWakesAllQueuedRequestsAndKeepsMultiSlotPeakBounded)
{
    auto executor = std::make_shared<FakeExecutor>();
    auto* observer = executor.get();
    observer->Block();
    auto options = MakeOptions(2, 16, std::chrono::milliseconds(150));
    const auto shutdown = options.shutdown;
    ExecutionRuntime runtime(RuntimeAbi(std::move(executor)), options);
    std::vector<std::future<ExecutionOutcome>> callers;
    for (int index = 0; index < 12; ++index) {
        callers.push_back(std::async(std::launch::async, [&] { return Calculate(runtime, "{}"); }));
    }
    EXPECT_TRUE(observer->WaitEntered());
    for (auto& caller : callers) {
        EXPECT_EQ(std::future_status::ready, caller.wait_for(std::chrono::seconds(1)));
        EXPECT_NE(ExecutionCode::kSucceeded, caller.get().Code());
    }
    EXPECT_LE(observer->calls.load(), 2);
    EXPECT_TRUE(shutdown->Faulted());
    EXPECT_EQ(ExecutionRuntimeState::kFaulted, runtime.State());
    observer->Release();
    runtime.Stop();
    EXPECT_EQ(ExecutionRuntimeState::kStopped, runtime.State());
}

TEST(ExecutionRuntimeTest, DisabledWatchdogStillReleasesHandlersOnStopAndKeepsExecutorAlive)
{
    auto executor = std::make_shared<FakeExecutor>();
    auto* observer = executor.get();
    observer->Block();
    auto options = MakeOptions(1, 8, std::chrono::milliseconds(0));
    dcp::plugin::test_fixture::ConfigureExecution(options, [&](auto& configuration) {
        configuration.execution.shutdownTimeout = std::chrono::milliseconds(50);
    });
    const auto shutdown = options.shutdown;
    ExecutionRuntime runtime(RuntimeAbi(std::move(executor)), options);
    auto caller = std::async(std::launch::async, [&] { return Calculate(runtime, "{}"); });
    EXPECT_TRUE(observer->WaitEntered());
    runtime.RequestStop();
    const auto deadline = shutdown->Deadline();
    runtime.RequestStop();
    EXPECT_EQ(deadline, shutdown->Deadline());
    EXPECT_EQ(std::future_status::ready, caller.wait_for(std::chrono::seconds(1)));
    EXPECT_EQ(ExecutionCode::kStopping, caller.get().Code());
    EXPECT_FALSE(runtime.WaitStopped());
    EXPECT_EQ(1, observer->calls.load());
    observer->Release();
    // 截止时间已过仍可再次观察实际执行收敛；重复 Stop 不刷新期限。
    for (int attempt = 0; attempt < 100 && !runtime.WaitStopped(); ++attempt) {
        std::this_thread::yield();
    }
    EXPECT_EQ(deadline, shutdown->Deadline());
}

TEST(ExecutionRuntimeTest, CompletionAndTimeoutRaceNeverRestartsFaultedRuntime)
{
    for (int attempt = 0; attempt < 30; ++attempt) {
        auto executor = std::make_shared<FakeExecutor>();
        auto* observer = executor.get();
        ExecutionRuntime runtime(RuntimeAbi(std::move(executor)), MakeOptions(1, 0, std::chrono::milliseconds(1)));
        const auto result = Calculate(runtime, "{}");
        if (result.Code() == ExecutionCode::kSucceeded) {
            EXPECT_EQ(1, observer->calls.load());
        } else {
            EXPECT_EQ(ExecutionRuntimeState::kFaulted, runtime.State());
            EXPECT_EQ(ExecutionCode::kUnavailable, Calculate(runtime, "{}").Code());
        }
        runtime.Stop();
        EXPECT_EQ(ExecutionRuntimeState::kStopped, runtime.State());
    }
}

TEST(ExecutionRuntimeTest, AsyncQueueReturnsBeforeExecutionAndKeepsCapacityBounded)
{
    auto executor = std::make_shared<FakeExecutor>();
    auto* observer = executor.get();
    observer->Block();
    ExecutionRuntime runtime(RuntimeAbi(std::move(executor)), MakeOptions(1, 1));
    auto first = StartCalculate(runtime, "{}");
    test::ScopeExit cleanup([&] {
        observer->Release();
        runtime.RequestStop();
        test::RequireTestDrain(runtime.WaitStopped(), "ExecutionRuntime 异步队列尾部");
    });
    ASSERT_TRUE(observer->WaitEntered());
    auto queued = StartCalculate(runtime, "{}");
    auto rejected = StartCalculate(runtime, "{}");
    EXPECT_EQ(std::future_status::timeout, first.wait_for(std::chrono::milliseconds(0)));
    EXPECT_EQ(std::future_status::timeout, queued.wait_for(std::chrono::milliseconds(0)));
    EXPECT_EQ(ExecutionCode::kUnavailable, rejected.get().Code());
    observer->Release();
    EXPECT_TRUE(first.get().IsSucceeded());
    EXPECT_TRUE(queued.get().IsSucceeded());
    runtime.Stop();
    EXPECT_EQ(2, observer->calls.load());
}

TEST(ExecutionRuntimeTest, StopWaitsForCompletionTail)
{
    ExecutionRuntime runtime(RuntimeAbi(), MakeOptions());
    std::promise<void> entered;
    std::promise<void> release;
    auto released = release.get_future().share();
    runtime.CalculateAsync(PreparedTask(test::MakePluginRequest("{}")), [&](ExecutionOutcome) {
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

TEST(ExecutionRuntimeDeathTest, ExitReporterCaptureMayQueryTrackerWhenReplacedOrWithdrawn)
{
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    ASSERT_EXIT(
        {
            // 锁内销毁捕获会阻塞同一账本查询；进程期限保证负例不会挂住测试套件。
            ::alarm(3);
            struct Tail
            {
                std::weak_ptr<ExecutionTracker> tracker;
                bool* destroyed = nullptr;
                ~Tail()
                {
                    if (const auto owner = tracker.lock()) {
                        *destroyed = owner->Snapshot().pendingReports == 0;
                    }
                }
            };
            auto tracker = std::make_shared<ExecutionTracker>();
            for (const bool withdraw : {false, true}) {
                bool destroyed = false;
                auto tail = std::make_shared<Tail>();
                tail->tracker = tracker;
                tail->destroyed = &destroyed;
                tracker->SetExitReporter([tail](auto, const auto&) { return true; });
                tail.reset();
                if (withdraw) {
                    tracker->SetExitReporter({});
                } else {
                    tracker->SetExitReporter([](auto, const auto&) { return true; });
                }
                if (!destroyed) {
                    std::_Exit(1);
                }
            }
            tracker.reset();
            std::_Exit(0);
        },
        ::testing::ExitedWithCode(0), ""
    );
}

TEST(ExecutionRuntimeTest, TimedOutExecutionRetainsFinalReportUntilDrainCompletes)
{
    using namespace std::chrono_literals;
    auto executor = std::make_shared<FakeExecutor>();
    auto* observer = executor.get();
    observer->Block();
    auto options = MakeOptions(1, 1, 0ms);
    dcp::plugin::test_fixture::ConfigureExecution(options, [&](auto& configuration) {
        configuration.execution.shutdownTimeout = 20ms;
    });
    ExecutionRuntime runtime(RuntimeAbi(std::move(executor)), options);
    auto tracker = std::make_shared<ExecutionTracker>();
    std::promise<void> reportEntered;
    auto entered = reportEntered.get_future();
    std::promise<void> releaseReport;
    auto release = releaseReport.get_future().share();
    std::atomic<bool> reporterReturned{false};
    tracker->SetExitReporter([&](execution_contract::ExecutionState state, const std::string&) {
        EXPECT_EQ(state.phase, execution_contract::ExecutionPhase::kDrained);
        EXPECT_EQ(runtime.Snapshot().running, 0U);
        reportEntered.set_value();
        release.wait();
        reporterReturned = true;
        return true;
    });
    const std::string taskId{"root"};
    auto request = PreparedTask(test::MakePluginRequest("{}"));
    PluginExecutionBudget budget;
    budget.deadline = std::chrono::steady_clock::now() + 50ms;
    budget.executionLease = tracker->Admit(taskId);
    auto result = test::StartCalculate(runtime, std::move(request), std::move(budget));
    const bool executionEntered = observer->WaitEntered();
    EXPECT_TRUE(executionEntered);
    const bool resultReady = result.wait_for(1s) == std::future_status::ready;
    EXPECT_TRUE(resultReady);
    if (resultReady) {
        const auto timeout = result.get();
        EXPECT_EQ(timeout.Code(), ExecutionCode::kTimeout);
        EXPECT_EQ(timeout.ExecutionMayContinue(), executionEntered);
    }
    observer->Release();
    const bool reportIsRunning = entered.wait_for(1s) == std::future_status::ready;
    EXPECT_TRUE(reportIsRunning);
    runtime.RequestStop();
    auto stopping = std::async(std::launch::async, [&] { return runtime.WaitStopped(); });
    const bool stopReturned = stopping.wait_for(100ms) == std::future_status::ready;
    if (reportIsRunning) {
        EXPECT_TRUE(stopReturned);
        EXPECT_FALSE(reporterReturned.load());
    }
    // 失败路径也先放行报告，避免测试自身因等待一个被它阻塞的 join 而挂死。
    releaseReport.set_value();
    if (stopReturned && reportIsRunning) {
        EXPECT_FALSE(stopping.get());
    } else {
        stopping.get();
    }
    const auto drainedBy = std::chrono::steady_clock::now() + 1s;
    bool drained = false;
    do {
        drained = runtime.WaitStopped();
        if (!drained) {
            std::this_thread::sleep_for(1ms);
        }
    } while (!drained && std::chrono::steady_clock::now() < drainedBy);
    EXPECT_TRUE(drained);
    EXPECT_TRUE(reporterReturned.load());
    tracker->SetExitReporter({});
}

TEST(ExecutionRuntimeTest, StopCallbackCanRequestStopAgainAndDrainWaitsForItsTail)
{
    auto executor = std::make_shared<FakeExecutor>();
    auto* observer = executor.get();
    observer->Block();
    ExecutionRuntime runtime(RuntimeAbi(std::move(executor)), MakeOptions(1, 1));
    auto first = StartCalculate(runtime, "{}");
    const bool entered = observer->WaitEntered();
    if (!entered) {
        observer->Release();
        ADD_FAILURE() << "算法没有进入阻塞点";
        return;
    }
    std::promise<void> callbackEntered;
    std::promise<void> releaseCallback;
    auto callbackReleased = releaseCallback.get_future().share();
    std::atomic<int> callbackCount{0};
    runtime.CalculateAsync(PreparedTask(test::MakePluginRequest("{}")), [&](ExecutionOutcome outcome) {
        EXPECT_EQ(outcome.Code(), ExecutionCode::kStopping);
        EXPECT_FALSE(outcome.ExecutionMayContinue());
        ++callbackCount;
        runtime.RequestStop();
        callbackEntered.set_value();
        callbackReleased.wait();
    });
    auto stopRequest = std::async(std::launch::async, [&] { runtime.RequestStop(); });
    auto enteredFuture = callbackEntered.get_future();
    const bool callbackIsRunning = enteredFuture.wait_for(std::chrono::seconds(1)) == std::future_status::ready;
    EXPECT_TRUE(callbackIsRunning);
    observer->Release();
    first.get();
    auto stopped = std::async(std::launch::async, [&] { return runtime.WaitStopped(); });
    EXPECT_EQ(stopped.wait_for(std::chrono::milliseconds(20)), std::future_status::timeout);
    releaseCallback.set_value();
    stopRequest.get();
    EXPECT_TRUE(stopped.get());
    EXPECT_EQ(callbackCount.load(), 1);
}

TEST(ExecutionRuntimeTest, InjectedActivityMustMatchFrozenRunningLimit)
{
    auto executor = std::make_shared<FakeExecutor>();
    auto options = MakeOptions(2);
    options.activity = std::make_shared<RuntimeActivity>(1);
    EXPECT_THROW(ExecutionRuntime(RuntimeAbi(executor), options), std::invalid_argument);
    options.activity = std::make_shared<RuntimeActivity>(2);
    EXPECT_NO_THROW(ExecutionRuntime(RuntimeAbi(executor), options));
}

TEST(ExecutionRuntimeTest, RequestCaptureDestructionStillHoldsLocalActivity)
{
    struct RequestTail
    {
        std::promise<void> entered;
        std::shared_future<void> release;
        ~RequestTail()
        {
            entered.set_value();
            release.wait();
        }
    };
    auto executor = std::make_shared<FakeExecutor>();
    auto activity = std::make_shared<RuntimeActivity>(1);
    auto options = MakeOptions();
    options.activity = activity;
    ExecutionRuntime runtime(RuntimeAbi(executor), options);
    std::promise<void> release;
    auto tail = std::make_shared<RequestTail>();
    auto entered = tail->entered.get_future();
    tail->release = release.get_future().share();
    test::ScopeExit cleanup([&] {
        release.set_value();
        runtime.Stop();
    });
    PluginExecutionBudget budget;
    budget.stopRequested = [tail] { return false; };
    tail.reset();
    std::promise<ExecutorOutcome> first;
    auto firstResult = first.get_future();
    runtime.CalculateAsync(PreparedTask(test::MakePluginRequest("{}")), std::move(budget), [&](auto result) {
        first.set_value(std::move(result));
    });
    ASSERT_EQ(firstResult.wait_for(std::chrono::seconds(1)), std::future_status::ready);
    ASSERT_EQ(entered.wait_for(std::chrono::seconds(1)), std::future_status::ready);
    EXPECT_EQ(activity->Active(), 1U);
    auto second = StartCalculate(runtime, "{}");
    EXPECT_EQ(second.wait_for(std::chrono::milliseconds(20)), std::future_status::timeout);
    EXPECT_EQ(executor->calls.load(), 1);
    cleanup.Run();
    ASSERT_EQ(second.wait_for(std::chrono::seconds(1)), std::future_status::ready);
    EXPECT_EQ(activity->Active(), 0U);
}

TEST(ExecutionRuntimeTest, RejectsZeroRunningLimit)
{
    EXPECT_THROW(ExecutionRuntime(RuntimeAbi(), MakeOptions(0)), std::invalid_argument);
}

struct ResultFixture
{
    ExecutionOutcome result = ExecutionOutcome::Failed(ExecutionCode::kInternal, "尚未配置结果");
    std::size_t observedLimit = 0;

    std::shared_ptr<AbiPlugin> CreatePlugin()
    {
        return test_fixture::MakeAbiPlugin(
            test::TestDescriptor(),
            [this](const dcp_plugin_call& call, dcp_plugin_buffer& output) {
                observedLimit = call.max_result_bytes;
                call.emit(call.user, DCP_PLUGIN_MESSAGE, Borrow(result.message));
                if (result.IsSucceeded()) {
                    return test_fixture::ReturnBytes(output, std::move(result).TakeResultData());
                }
                call.emit(
                    call.user, DCP_PLUGIN_DIAGNOSTICS, Borrow(std::get<ExecutionFailure>(result.value).diagnostics)
                );
                return static_cast<int32_t>(DCP_PLUGIN_FAILED);
            }
        );
    }
};

TEST(ExecutionRuntimeTest, PreservesResultLimitsAndFailureDiagnostics)
{
    ResultFixture observer;
    auto options = MakeOptions();
    ExecutionRuntime runtime(observer.CreatePlugin(), options);
    for (const auto& result :
         {std::string("{}"), std::string("[]"), std::string(""), std::string("x"), std::string(64, 'x')}) {
        observer.result = ExecutionOutcome::Succeeded(result);
        EXPECT_EQ(result, std::get<ExecutionSuccess>(Calculate(runtime, "{}", 64).value).result);
    }
    observer.result = ExecutionOutcome::Succeeded(std::string(65, 'x'));
    EXPECT_EQ(ExecutionCode::kExecutionFailed, Calculate(runtime, "{}", 64).Code());
    EXPECT_EQ(runtime.Snapshot().rejectedResults, 1U);
    observer.result = ExecutionOutcome::Failed(ExecutionCode::kExecutionFailed, "计算失败", R"({"converged":false})");
    EXPECT_EQ(R"({"converged":false})", std::get<ExecutionFailure>(Calculate(runtime, "{}", 64).value).diagnostics);
    for (const auto& result : {std::string("not-json"), std::string(65, 'x')}) {
        observer.result = ExecutionOutcome::Failed(ExecutionCode::kExecutionFailed, "计算失败", result);
        const auto outcome = Calculate(runtime, "{}", 64);
        if (result.size() <= 64) {
            EXPECT_EQ(result, std::get<ExecutionFailure>(outcome.value).diagnostics);
        } else {
            EXPECT_TRUE(std::get<ExecutionFailure>(outcome.value).diagnostics.empty());
        }
        EXPECT_EQ("计算失败", outcome.message);
    }
}

TEST(ExecutionRuntimeTest, NormalizesRawCandidateFailureAndDiagnosticBounds)
{
    const auto bound = [](ExecutionOutcome raw) { return BoundCandidateResult(std::move(raw), 128 * 1024).outcome; };
    const auto malformed = bound({ExecutionFailure{ExecutionCode::kSucceeded, {}, {}}, "非法作者失败码"});
    EXPECT_EQ(malformed.Code(), ExecutionCode::kInternal);
    EXPECT_FALSE(malformed.IsSucceeded());

    const auto bounded = bound(
        ExecutionOutcome::Failed(ExecutionCode::kExecutionFailed, std::string(4097, 'm'), std::string(64 * 1024, 'd'))
    );
    EXPECT_EQ(bounded.message.size(), 4096U);
    EXPECT_EQ(std::get<ExecutionFailure>(bounded.value).diagnostics.size(), 64U * 1024U);

    const auto oversized =
        bound(ExecutionOutcome::Failed(ExecutionCode::kExecutionFailed, "诊断超限", std::string(64 * 1024 + 1, 'd')));
    EXPECT_TRUE(std::get<ExecutionFailure>(oversized.value).diagnostics.empty());
    EXPECT_EQ(std::get<ExecutionFailure>(oversized.value).diagnostics.capacity(), std::string{}.capacity());
}

TEST(ExecutionRuntimeTest, BoundedCandidateMessagesPreserveCompleteUtf8Characters)
{
    ResultFixture observer;
    ExecutionRuntime runtime(observer.CreatePlugin(), MakeOptions());
    const std::string diagnostics("\xff\0\x80", 3);
    // 分别覆盖中文恰好结束于 4096 字节，以及中文跨过字节边界；期望独立构造。
    for (const std::size_t prefixSize : {4093U, 4094U, 4095U}) {
        SCOPED_TRACE(prefixSize);
        const auto message = std::string(prefixSize, 'm') + "中";
        const auto expected = prefixSize == 4093U ? message : std::string(prefixSize, 'm');
        for (const bool succeeded : {false, true}) {
            SCOPED_TRACE(succeeded);
            observer.result = succeeded
                                  ? ExecutionOutcome::Succeeded("{}", message)
                                  : ExecutionOutcome::Failed(ExecutionCode::kExecutionFailed, message, diagnostics);
            const auto outcome = Calculate(runtime, "{}", 128);
            EXPECT_EQ(outcome.IsSucceeded(), succeeded);
            EXPECT_EQ(outcome.message, expected);
            EXPECT_LE(outcome.message.capacity(), 4096U);
            if (!succeeded) {
                EXPECT_EQ(std::get<ExecutionFailure>(outcome.value).diagnostics, diagnostics);
            }
        }
    }
}

TEST(ExecutionRuntimeTest, CandidateMetadataKeepsOnlyBoundedCapacityAfterExecution)
{
    ResultFixture observer;
    auto options = MakeOptions();

    ExecutionRuntime runtime(observer.CreatePlugin(), options);
    std::string message = "计算失败";
    std::string diagnostics = "诊断正文";
    message.reserve(128 * 1024);
    diagnostics.reserve(128 * 1024);
    observer.result =
        ExecutionOutcome::Failed(ExecutionCode::kExecutionFailed, std::move(message), std::move(diagnostics));

    const auto failure = Calculate(runtime, "{}", 128 * 1024);

    EXPECT_EQ(failure.message, "计算失败");
    EXPECT_EQ(std::get<ExecutionFailure>(failure.value).diagnostics, "诊断正文");
    EXPECT_LE(failure.message.capacity(), 4096U);
    EXPECT_LE(std::get<ExecutionFailure>(failure.value).diagnostics.capacity(), 64U * 1024U);

    std::string successMessage = "完成";
    successMessage.reserve(128 * 1024);
    observer.result = ExecutionOutcome::Succeeded("{}", std::move(successMessage));
    {
        const auto success = Calculate(runtime, "{}", 128 * 1024);
        EXPECT_TRUE(success.IsSucceeded());
        EXPECT_EQ(success.message, "完成");
        EXPECT_LE(success.message.capacity(), 4096U);
    }
    runtime.Stop();
}

PluginExecutionBudget MakeBudget(std::chrono::milliseconds remaining)
{
    PluginExecutionBudget budget;
    budget.deadline = std::chrono::steady_clock::now() + remaining;
    return budget;
}

std::future<ExecutionOutcome> StartWithBudget(
    ExecutionRuntime& runtime, std::string data, PluginExecutionBudget budget, std::size_t maxResultBytes = 128
)
{
    return test::StartCalculate(
        runtime, PreparedTask(test::MakePluginRequest(std::move(data)), 64, maxResultBytes), budget
    );
}

TEST(ExecutionRuntimeTest, ExpiredBudgetDoesNotInvokeAlgorithmOrFaultRuntime)
{
    auto executor = std::make_shared<FakeExecutor>();
    auto* observer = executor.get();
    ExecutionRuntime runtime(RuntimeAbi(std::move(executor)), MakeOptions(1, 1, std::chrono::milliseconds::zero()));
    const auto expired = StartWithBudget(runtime, "{}", MakeBudget(std::chrono::milliseconds::zero())).get();
    EXPECT_EQ(expired.Code(), ExecutionCode::kTimeout);
    EXPECT_FALSE(expired.ExecutionMayContinue());
    EXPECT_EQ(observer->calls.load(), 0);
    EXPECT_EQ(runtime.State(), ExecutionRuntimeState::kRunning);
    EXPECT_TRUE(Calculate(runtime, "{}").IsSucceeded());
}

TEST(ExecutionRuntimeTest, QueuedCallerDeadlineReleasesBytesWithoutInvokingAlgorithm)
{
    auto executor = std::make_shared<FakeExecutor>();
    auto* observer = executor.get();
    observer->Block();
    auto options = MakeOptions(1, 1, std::chrono::milliseconds::zero());
    dcp::plugin::test_fixture::ConfigureExecution(options, [&](auto& configuration) {
        configuration.execution.maxQueuedInputBytes = 2;
    });
    options.admission =
        std::make_shared<RuntimeAdmission>(2, 64 + options.configuration->execution.maxQueuedInputBytes);
    ExecutionRuntime runtime(RuntimeAbi(std::move(executor)), options);
    auto first = StartCalculate(runtime, "{}");
    const bool entered = observer->WaitEntered();
    if (!entered) {
        observer->Release();
        ADD_FAILURE() << "算法没有进入阻塞点";
        return;
    }
    auto expired = StartWithBudget(runtime, "{}", MakeBudget(std::chrono::milliseconds(100)));
    const bool returned = expired.wait_for(std::chrono::seconds(1)) == std::future_status::ready;
    EXPECT_TRUE(returned);
    if (returned) {
        const auto result = expired.get();
        EXPECT_EQ(result.Code(), ExecutionCode::kTimeout);
        EXPECT_FALSE(result.ExecutionMayContinue());
        EXPECT_EQ(observer->calls.load(), 1);
    }
    // future 就绪不证明通知尾部已退出；先等待实际会话预留归还，再核对排队字节与替代准入。
    const auto releaseDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    while (options.admission->Snapshot().sessions != 1 && std::chrono::steady_clock::now() < releaseDeadline) {
        std::this_thread::yield();
    }
    EXPECT_EQ(options.admission->Snapshot().sessions, 1U);
    const auto snapshot = runtime.Snapshot();
    EXPECT_EQ(snapshot.state, ExecutionRuntimeState::kRunning);
    EXPECT_EQ(snapshot.queued, 0);
    EXPECT_EQ(snapshot.queuedSize, 0);
    auto replacement = StartCalculate(runtime, "{}");
    observer->Release();
    EXPECT_TRUE(first.get().IsSucceeded());
    EXPECT_TRUE(replacement.get().IsSucceeded());
    runtime.Stop();
    EXPECT_EQ(observer->calls.load(), 2);
}

TEST(ExecutionRuntimeTest, CallerTimeoutKeepsActualSlotAndCompletesOnlyOnce)
{
    auto executor = std::make_shared<FakeExecutor>();
    auto* observer = executor.get();
    observer->Block();
    ExecutionRuntime runtime(RuntimeAbi(std::move(executor)), MakeOptions(1, 0, std::chrono::milliseconds::zero()));
    std::promise<ExecutionOutcome> completed;
    auto result = completed.get_future();
    std::atomic<int> completions{0};
    runtime.CalculateAsync(
        PreparedTask(test::MakePluginRequest("{}")), MakeBudget(std::chrono::milliseconds(100)),
        [&](ExecutionOutcome outcome) {
            if (++completions == 1) {
                completed.set_value(std::move(outcome));
            }
        }
    );
    const bool entered = observer->WaitEntered();
    const bool returned = result.wait_for(std::chrono::seconds(1)) == std::future_status::ready;
    EXPECT_TRUE(entered);
    EXPECT_TRUE(returned);
    if (returned) {
        const auto outcome = result.get();
        EXPECT_EQ(outcome.Code(), ExecutionCode::kTimeout);
        EXPECT_TRUE(outcome.ExecutionMayContinue());
        EXPECT_EQ(runtime.State(), ExecutionRuntimeState::kRunning);
        EXPECT_EQ(runtime.Snapshot().running, 1);
        EXPECT_EQ(runtime.Snapshot().timedOutRunning, 1);
        EXPECT_EQ(Calculate(runtime, "{}").Code(), ExecutionCode::kUnavailable);
    }
    observer->Release();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    while (runtime.Snapshot().running != 0 && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    EXPECT_EQ(runtime.Snapshot().running, 0);
    EXPECT_EQ(runtime.Snapshot().timedOutRunning, 0);
    EXPECT_TRUE(Calculate(runtime, "{}").IsSucceeded());
    runtime.Stop();
    EXPECT_EQ(completions.load(), 1);
    EXPECT_EQ(observer->calls.load(), 2);
}

TEST(ExecutionRuntimeTest, QueueBytesAreBoundedIndependentlyOfRequestCount)
{
    auto executor = std::make_shared<FakeExecutor>();
    auto* observer = executor.get();
    observer->Block();
    auto options = MakeOptions(1, 8, std::chrono::milliseconds::zero());
    dcp::plugin::test_fixture::ConfigureExecution(options, [&](auto& configuration) {
        configuration.execution.maxQueuedInputBytes = 4;
    });
    ExecutionRuntime runtime(RuntimeAbi(std::move(executor)), options);
    auto first = StartCalculate(runtime, "{}");
    const bool entered = observer->WaitEntered();
    if (!entered) {
        observer->Release();
        ADD_FAILURE() << "算法没有进入阻塞点";
        return;
    }
    auto queued = StartCalculate(runtime, "xxxx");
    auto rejected = StartCalculate(runtime, "x");
    EXPECT_EQ(rejected.get().Code(), ExecutionCode::kUnavailable);
    const auto full = runtime.Snapshot();
    EXPECT_EQ(full.running, 1);
    EXPECT_EQ(full.queued, 1);
    EXPECT_EQ(full.queuedSize, 4);
    observer->Release();
    EXPECT_TRUE(first.get().IsSucceeded());
    EXPECT_TRUE(queued.get().IsSucceeded());
    runtime.Stop();
    EXPECT_EQ(runtime.Snapshot().queuedSize, 0);
    EXPECT_EQ(observer->calls.load(), 2);
}

TEST(ExecutionRuntimeTest, HardWatchdogStillFaultsAfterCallerTimeout)
{
    auto executor = std::make_shared<FakeExecutor>();
    auto* observer = executor.get();
    observer->Block();
    auto options = MakeOptions(1, 0, std::chrono::milliseconds(150));
    const auto shutdown = options.shutdown;
    ExecutionRuntime runtime(RuntimeAbi(std::move(executor)), options);
    auto result = StartWithBudget(runtime, "{}", MakeBudget(std::chrono::milliseconds(40)));
    const bool returned = result.wait_for(std::chrono::seconds(1)) == std::future_status::ready;
    EXPECT_TRUE(returned);
    if (returned) {
        const auto outcome = result.get();
        EXPECT_EQ(outcome.Code(), ExecutionCode::kTimeout);
        EXPECT_TRUE(outcome.ExecutionMayContinue());
        EXPECT_TRUE(shutdown->WaitForRequest(std::chrono::milliseconds(500)));
        EXPECT_TRUE(shutdown->Faulted());
        EXPECT_EQ(runtime.State(), ExecutionRuntimeState::kFaulted);
        EXPECT_EQ(Calculate(runtime, "{}").Code(), ExecutionCode::kUnavailable);
    }
    observer->Release();
    runtime.Stop();
    EXPECT_EQ(observer->calls.load(), 1);
}

TEST(ExecutionRuntimeTest, FixedOperationResultLimitAndInvalidCapacityAreEnforced)
{
    ResultFixture observer;
    auto fixed = MakeOptions();
    ExecutionRuntime runtime(observer.CreatePlugin(), fixed);
    observer.result = ExecutionOutcome::Succeeded(std::string(6, 'x'));
    const auto oversized = StartWithBudget(runtime, "{}", MakeBudget(std::chrono::seconds(1)), 5).get();
    EXPECT_EQ(oversized.Code(), ExecutionCode::kExecutionFailed);
    EXPECT_FALSE(oversized.IsSucceeded());
    EXPECT_EQ(observer.observedLimit, 5U);
    EXPECT_EQ(runtime.Snapshot().rejectedResults, 1U);
    observer.result = ExecutionOutcome::Succeeded(std::string(5, 'x'));
    EXPECT_TRUE(StartWithBudget(runtime, "{}", MakeBudget(std::chrono::seconds(1)), 5).get().IsSucceeded());
    EXPECT_EQ(runtime.Snapshot().rejectedResults, 1U);
    auto options = MakeOptions();
    dcp::plugin::test_fixture::ConfigureExecution(options, [&](auto& configuration) {
        configuration.execution.maxQueuedInputBytes = 0;
    });
    EXPECT_THROW(ExecutionRuntime(RuntimeAbi(), options), std::invalid_argument);
    options = MakeOptions();
    dcp::plugin::test_fixture::ConfigureExecution(options, [&](auto& configuration) {
        configuration.execution.executionTimeout = std::chrono::milliseconds(-1);
    });
    EXPECT_THROW(ExecutionRuntime(RuntimeAbi(), options), std::invalid_argument);
}

TEST(ExecutionRuntimeTest, LateOversizedCandidateIsCountedOnceAfterCallerTimeout)
{
    auto executor = std::make_shared<FakeExecutor>();
    auto* observer = executor.get();
    observer->Block();
    auto options = MakeOptions(1, 0, std::chrono::milliseconds::zero());
    ExecutionRuntime runtime(RuntimeAbi(std::move(executor)), options);
    test::ScopeExit release([&] { observer->Release(); });
    auto result = StartWithBudget(runtime, "{}", MakeBudget(std::chrono::milliseconds(100)), 5);
    ASSERT_TRUE(observer->WaitEntered());
    ASSERT_EQ(result.wait_for(std::chrono::seconds(1)), std::future_status::ready);
    EXPECT_EQ(result.get().Code(), ExecutionCode::kTimeout);
    EXPECT_EQ(runtime.Snapshot().rejectedResults, 0U);
    observer->Release();
    runtime.Stop();
    EXPECT_EQ(runtime.Snapshot().rejectedResults, 1U);
}

TEST(ExecutionRuntimeTest, LateOversizedCandidateIsCountedOnceAfterCancellation)
{
    auto executor = std::make_shared<FakeExecutor>();
    auto* observer = executor.get();
    observer->Block();
    ExecutionRuntime runtime(RuntimeAbi(std::move(executor)), MakeOptions(1, 0, std::chrono::milliseconds::zero()));
    test::ScopeExit release([&] { observer->Release(); });
    auto tracker = std::make_shared<ExecutionTracker>();
    const std::string taskId = "cancelled-oversized";
    auto budget = MakeBudget(std::chrono::seconds(2));
    budget.executionLease = tracker->Admit(taskId);
    auto result = StartWithBudget(runtime, "{}", std::move(budget), 5);
    ASSERT_TRUE(observer->WaitEntered());
    EXPECT_TRUE(tracker->Cancel(taskId, ExecutionCode::kCancelled));
    EXPECT_TRUE(runtime.Cancel(taskId, ExecutionCode::kCancelled));
    ASSERT_EQ(result.wait_for(std::chrono::seconds(1)), std::future_status::ready);
    const auto outcome = result.get();
    EXPECT_EQ(outcome.Code(), ExecutionCode::kCancelled);
    EXPECT_TRUE(outcome.ExecutionMayContinue());
    EXPECT_EQ(runtime.Snapshot().rejectedResults, 0U);
    EXPECT_EQ(runtime.Snapshot().running, 1U);
    observer->Release();
    runtime.RequestStop();
    EXPECT_TRUE(runtime.WaitStopped());
    EXPECT_EQ(runtime.Snapshot().rejectedResults, 1U);
    EXPECT_EQ(runtime.Snapshot().running, 0U);
    const auto exited = tracker->Find(taskId);
    if (!exited) {
        FAIL() << "缺少取消任务的准确退出状态";
        return;
    }
    EXPECT_EQ(exited->phase, execution_contract::ExecutionPhase::kDrained);
}

TEST(ExecutionRuntimeTest, TimedOutCallbackTailKeepsSlotAfterAlgorithmReturns)
{
    using namespace std::chrono_literals;
    auto executor = std::make_shared<FakeExecutor>();
    auto* observer = executor.get();
    observer->Block();
    auto options = MakeOptions(1, 0, 0ms);
    dcp::plugin::test_fixture::ConfigureExecution(options, [&](auto& configuration) {
        configuration.execution.shutdownTimeout = 40ms;
    });
    ExecutionRuntime runtime(RuntimeAbi(std::move(executor)), options);
    std::promise<void> entered;
    std::promise<void> release;
    auto released = release.get_future().share();
    auto tracker = std::make_shared<ExecutionTracker>();
    const std::string taskId{"root"};
    auto request = PreparedTask(test::MakePluginRequest("{}"));
    auto budget = MakeBudget(30ms);
    budget.executionLease = tracker->Admit(taskId);
    runtime.CalculateAsync(std::move(request), std::move(budget), [&](ExecutionOutcome outcome) {
        EXPECT_EQ(outcome.Code(), ExecutionCode::kTimeout);
        entered.set_value();
        released.wait();
    });
    EXPECT_TRUE(observer->WaitEntered());
    const auto notified = entered.get_future().wait_for(1s);
    EXPECT_EQ(notified, std::future_status::ready);
    observer->Release();
    const auto returnedBy = std::chrono::steady_clock::now() + 1s;
    bool returned = false;
    do {
        const auto state = tracker->Find(taskId);
        returned = state && state->phase == execution_contract::ExecutionPhase::kReturned;
        if (!returned) {
            std::this_thread::yield();
        }
    } while (!returned && std::chrono::steady_clock::now() < returnedBy);
    EXPECT_TRUE(returned);
    EXPECT_EQ(runtime.Snapshot().running, 1U);
    EXPECT_EQ(Calculate(runtime, "{}").Code(), ExecutionCode::kUnavailable);
    runtime.RequestStop();
    const auto firstDeadline = options.shutdown->Deadline();
    EXPECT_FALSE(runtime.WaitStopped());
    release.set_value();
    // running 清空后，通知线程仍可持有 Run；排空成功须等其成员和退出报告一并释放。
    const auto drainedBy = std::chrono::steady_clock::now() + 1s;
    bool drained = false;
    do {
        drained = runtime.WaitStopped();
        if (!drained) {
            std::this_thread::yield();
        }
    } while (!drained && std::chrono::steady_clock::now() < drainedBy);
    EXPECT_TRUE(drained);
    EXPECT_EQ(options.shutdown->Deadline(), firstDeadline);
    EXPECT_EQ(observer->calls.load(), 1);
}
TEST(ExecutionRuntimeTest, BlockedTimeoutNotificationDoesNotPauseOtherDeadlineOrWatchdog)
{
    using namespace std::chrono_literals;
    auto executor = std::make_shared<FakeExecutor>();
    auto* observer = executor.get();
    observer->Block();
    auto options = MakeOptions(2, 0, 150ms);
    const auto shutdown = options.shutdown;
    ExecutionRuntime runtime(RuntimeAbi(std::move(executor)), options);
    std::promise<void> entered;
    std::promise<void> release;
    auto released = release.get_future().share();
    runtime.CalculateAsync(
        PreparedTask(test::MakePluginRequest("{}")), MakeBudget(30ms),
        [&](ExecutionOutcome outcome) {
            EXPECT_EQ(outcome.Code(), ExecutionCode::kTimeout);
            entered.set_value();
            released.wait();
        }
    );
    EXPECT_TRUE(observer->WaitEntered());
    EXPECT_EQ(entered.get_future().wait_for(1s), std::future_status::ready);
    auto second = StartWithBudget(runtime, "{}", MakeBudget(60ms));
    const bool returned = second.wait_for(1s) == std::future_status::ready;
    EXPECT_TRUE(returned);
    if (returned) {
        EXPECT_EQ(second.get().Code(), ExecutionCode::kTimeout);
    }
    EXPECT_TRUE(shutdown->WaitForRequest(500ms));
    EXPECT_TRUE(shutdown->Faulted());
    EXPECT_EQ(runtime.State(), ExecutionRuntimeState::kFaulted);
    observer->Release();
    release.set_value();
    runtime.Stop();
}
TEST(ExecutionRuntimeTest, ExpiredQueuedCallbackStillConsumesQueueCountAndBytesUntilTailReturns)
{
    using namespace std::chrono_literals;
    auto executor = std::make_shared<FakeExecutor>();
    auto* observer = executor.get();
    observer->Block();
    auto options = MakeOptions(1, 1, 0ms);
    ExecutionRuntime runtime(RuntimeAbi(std::move(executor)), options);
    auto first = StartCalculate(runtime, "{}");
    EXPECT_TRUE(observer->WaitEntered());
    std::promise<void> entered;
    std::promise<void> release;
    auto released = release.get_future().share();
    runtime.CalculateAsync(
        PreparedTask(test::MakePluginRequest("xxxx")), MakeBudget(30ms),
        [&](ExecutionOutcome outcome) {
            EXPECT_EQ(outcome.Code(), ExecutionCode::kTimeout);
            entered.set_value();
            released.wait();
        }
    );
    EXPECT_EQ(entered.get_future().wait_for(1s), std::future_status::ready);
    EXPECT_EQ(runtime.Snapshot().queued, 1U);
    EXPECT_EQ(runtime.Snapshot().queuedSize, 4U);
    EXPECT_EQ(Calculate(runtime, "x").Code(), ExecutionCode::kUnavailable);
    release.set_value();
    observer->Release();
    EXPECT_TRUE(first.get().IsSucceeded());
    runtime.Stop();
    EXPECT_EQ(runtime.Snapshot().queuedSize, 0U);
    EXPECT_EQ(observer->calls.load(), 1);
}

class CachedTaskInputTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_directory = std::filesystem::temp_directory_path() / ("dcp-task-input-" + GenerateUuidV4());
        storage::FileStoreOptions options;
        options.directory = m_directory;
        options.maxTotalSize = payload::kChunkBytes;
        options.maxFileSize = 64 * payload::kChunkBytes;
        options.maxTotalSize = 192 * payload::kChunkBytes;
        options.minFreeSize = 0;
        m_files = std::make_unique<storage::FileStore>(options);
    }
    void TearDown() override
    {
        m_files.reset();
        std::filesystem::remove_all(m_directory);
    }
    PluginExecutionTask MakeTask(std::string bytes)
    {
        const auto id = GenerateUuidV4();
        EXPECT_FALSE(m_files->Reserve(id, std::max<std::size_t>(1, bytes.size())));
        auto started = m_files->BeginWrite(id, bytes.size());
        auto writer = std::get<storage::FileWriter>(std::move(started));
        for (std::size_t offset = 0; offset < bytes.size(); offset += payload::kChunkBytes) {
            EXPECT_FALSE(writer.Write(std::string_view(bytes).substr(offset, payload::kChunkBytes)));
        }
        EXPECT_TRUE(std::holds_alternative<storage::FilePublication>(writer.Commit()));
        auto file = writer.TakeFile();
        return {
            id,
            {{"compute", PayloadEncoding::kProtobuf, PayloadEncoding::kProtobuf}, 64 * payload::kChunkBytes, 128},
            payload::Payload(std::get<storage::FileLease>(std::move(file)))
        };
    }
    std::future<ExecutionOutcome> StartTask(
        ExecutionRuntime& runtime, PluginExecutionTask request, PluginExecutionBudget budget
    )
    {
        auto promise = std::make_shared<std::promise<ExecutionOutcome>>();
        auto future = promise->get_future();
        runtime.CalculateAsync(std::move(request), std::move(budget), [promise](ExecutionOutcome outcome) {
            promise->set_value(std::move(outcome));
        });
        return future;
    }
    std::filesystem::path m_directory;
    std::unique_ptr<storage::FileStore> m_files;
};

TEST_F(CachedTaskInputTest, QueueOwnsInputUntilExecutionAndStoreMayExit)
{
    auto executor = std::make_shared<FakeExecutor>();
    auto* observer = executor.get();
    observer->Block();
    ExecutionRuntime runtime(RuntimeAbi(std::move(executor)), MakeOptions(1, 1));
    auto first = StartCalculate(runtime, "{}");
    const bool entered = observer->WaitEntered();
    if (!entered) {
        observer->Release();
    }
    ASSERT_TRUE(entered);
    auto queued = StartTask(runtime, MakeTask("1"), MakeBudget(std::chrono::seconds(1)));
    EXPECT_EQ(runtime.Snapshot().queuedSize, 1U);
    EXPECT_EQ(observer->calls.load(), 1);
    // 队列尚未消费临时文件，TakeFile 的真实读取租约仍由输入持有。
    EXPECT_EQ(m_files->Snapshot().activeReaders, 1U);
    EXPECT_EQ(m_files->UsedSize(), 1U);
    m_files.reset();
    observer->Release();
    EXPECT_TRUE(first.get().IsSucceeded());
    auto result = queued.get();
    ASSERT_TRUE(result.IsSucceeded());
    EXPECT_EQ(std::move(result).TakeResultData(), R"({"echo":1})");
    runtime.Stop();
    for (const auto& entry : std::filesystem::directory_iterator(m_directory)) {
        EXPECT_NE(entry.path().extension(), ".bin");
    }
}

TEST_F(CachedTaskInputTest, ExpiredQueuedFileNeverCallsAlgorithm)
{
    auto executor = std::make_shared<FakeExecutor>();
    auto* observer = executor.get();
    observer->Block();
    ExecutionRuntime runtime(RuntimeAbi(std::move(executor)), MakeOptions(1, 1));
    auto first = StartCalculate(runtime, "{}");
    const bool entered = observer->WaitEntered();
    if (!entered) {
        observer->Release();
    }
    ASSERT_TRUE(entered);
    auto queued = StartTask(runtime, MakeTask("1"), MakeBudget(std::chrono::milliseconds(30)));
    const auto ready = queued.wait_for(std::chrono::seconds(1));
    observer->Release();
    ASSERT_EQ(ready, std::future_status::ready);
    EXPECT_EQ(queued.get().Code(), ExecutionCode::kTimeout);
    EXPECT_TRUE(first.get().IsSucceeded());
    runtime.Stop();
    EXPECT_EQ(observer->calls.load(), 1);
    EXPECT_EQ(m_files->UsedSize(), 0U);
}

TEST_F(CachedTaskInputTest, FileLengthAndMemoryCopyShareOneInputAdmission)
{
    auto executor = std::make_shared<FakeExecutor>();
    auto* observer = executor.get();
    auto options = MakeOptions(1, 0);
    options.admission = std::make_shared<RuntimeAdmission>(1, 1);
    ExecutionRuntime runtime(RuntimeAbi(std::move(executor)), options);
    auto result = StartTask(runtime, MakeTask("1"), MakeBudget(std::chrono::seconds(1))).get();
    EXPECT_TRUE(result.IsSucceeded()) << result.message;
    EXPECT_EQ(observer->calls.load(), 1);
    runtime.Stop();
    EXPECT_EQ(m_files->UsedSize(), 0U);
    EXPECT_EQ(options.admission->Snapshot().inputSize, 0U);
}

TEST_F(CachedTaskInputTest, CancellationRetainsExecutionSlotAfterConsumedTemporaryFileIsDeleted)
{
    auto executor = std::make_shared<FakeExecutor>();
    auto* observer = executor.get();
    observer->Block();
    ExecutionRuntime runtime(RuntimeAbi(std::move(executor)), MakeOptions(1, 0, std::chrono::milliseconds::zero()));
    auto tracker = std::make_shared<ExecutionTracker>();
    auto budget = MakeBudget(std::chrono::seconds(1));
    budget.executionLease = tracker->Admit("cached");
    auto result = StartTask(runtime, MakeTask("1"), std::move(budget));
    const bool entered = observer->WaitEntered();
    if (!entered) {
        observer->Release();
    }
    ASSERT_TRUE(entered);
    EXPECT_TRUE(tracker->Cancel("cached", ExecutionCode::kCancelled));
    EXPECT_TRUE(runtime.Cancel("cached", ExecutionCode::kCancelled));
    const auto ready = result.wait_for(std::chrono::seconds(1));
    if (ready == std::future_status::ready) {
        EXPECT_EQ(result.get().Code(), ExecutionCode::kCancelled);
        EXPECT_EQ(runtime.Snapshot().running, 1U);
        EXPECT_EQ(m_files->UsedSize(), 0U);
    }
    observer->Release();
    ASSERT_EQ(ready, std::future_status::ready);
    runtime.Stop();
    EXPECT_EQ(m_files->UsedSize(), 0U);
    EXPECT_EQ(observer->calls.load(), 1);
}

TEST_F(CachedTaskInputTest, LargeFileInputsReleaseTheFileBeforeExecution)
{
    for (const auto size : {32U * payload::kChunkBytes, 32U * payload::kChunkBytes + 1, 60U * payload::kChunkBytes}) {
        auto executor = std::make_shared<FakeExecutor>();
        auto* observer = executor.get();
        observer->arrayResult = true;
        auto options = MakeOptions(1, 0);
        options.admission = std::make_shared<RuntimeAdmission>(1, 64 * payload::kChunkBytes);

        ExecutionRuntime runtime(RuntimeAbi(std::move(executor)), options);
        auto result = StartTask(runtime, MakeTask(std::string(size, 'i')), MakeBudget(std::chrono::seconds(2))).get();
        EXPECT_TRUE(result.IsSucceeded()) << result.message;
        EXPECT_EQ(observer->calls.load(), 1);
        EXPECT_EQ(m_files->UsedSize(), 0U);
        result = ExecutionOutcome::Failed(ExecutionCode::kCancelled, "测试结果已消费");
        runtime.Stop();
    }
}

TEST_F(CachedTaskInputTest, OnlyTheNextExecutionBatchIsHotAndFarSmallInputSpills)
{
    auto executor = std::make_shared<FakeExecutor>();
    auto* observer = executor.get();
    observer->Block();
    auto options = MakeOptions(1, 3);
    options.children.files = std::shared_ptr<storage::FileStore>(m_files.get(), [](auto*) {});

    ExecutionRuntime runtime(RuntimeAbi(std::move(executor)), options);
    auto first = StartCalculate(runtime, "{}");
    const bool entered = observer->WaitEntered();
    if (!entered) {
        observer->Release();
    }
    ASSERT_TRUE(entered);
    auto next = StartCalculate(runtime, "next");
    auto cold = StartCalculate(runtime, "cold");
    EXPECT_EQ(runtime.Snapshot().queued, 2U);
    EXPECT_EQ(m_files->UsedSize(), 4U);
    observer->Release();
    EXPECT_TRUE(first.get().IsSucceeded());
    EXPECT_TRUE(next.get().IsSucceeded());
    EXPECT_TRUE(cold.get().IsSucceeded());
    runtime.Stop();
    EXPECT_EQ(m_files->UsedSize(), 0U);
}

TEST(PluginExecutionRequestTest, ReleaseInputSynchronouslyDestroysBytes)
{
    std::string input(128, 'x');
    const ExecutionRequest request("task", "compute", std::move(input));
    EXPECT_EQ(request.Input().size(), 128U);
    request.ReleaseInput();
    EXPECT_TRUE(request.Input().empty());
    EXPECT_EQ(request.Input().capacity(), std::string{}.capacity());
    request.ReleaseInput();
}

TEST(ExecutorOutcomeTest, MoveAssignmentReplacesThePreviousBuffer)
{
    auto previous = ExecutorOutcome::Succeeded(std::string(512, 'x'));
    auto replacement = ExecutorOutcome::Succeeded("a");
    auto& previousSuccess = std::get<ExecutorSuccess>(previous.value);
    auto& replacementSuccess = std::get<ExecutorSuccess>(replacement.value);
    const auto replacementCapacity = replacementSuccess.result.capacity();

    previous = std::move(replacement);

    EXPECT_EQ(previousSuccess.result, "a");
    EXPECT_EQ(previousSuccess.result.capacity(), replacementCapacity);
}
}  // namespace
class FifoExecutionFixture final
{
public:
    int32_t Execute(const dcp_plugin_call& call, dcp_plugin_buffer& output)
    {
        const auto name = View(call.input);
        if (name == "parent") {
            const dcp_plugin_children children{
                Borrow("test.child"),
                Borrow("calculate"),
                1,
                1,
                DCP_PLUGIN_COLLECT_ALL,
                nullptr,
                [](void*, uint64_t, dcp_plugin_bytes* input) -> int32_t {
                    *input = Borrow("{}");
                    return DCP_PLUGIN_OK;
                },
                [](void*, uint64_t, const dcp_plugin_child_result*) -> int32_t { return DCP_PLUGIN_OK; }
            };
            if (const auto status = call.workflow->invoke(call.user, &children); status != DCP_PLUGIN_OK) {
                return status;
            }
        }
        std::unique_lock<std::mutex> lock(mutex);
        order.emplace_back(name);
        if (name == "block") {
            entered.set_value();
            changed.wait(lock, [this] { return released; });
        }
        return test_fixture::ReturnBytes(output, "{}");
    }
    void Release()
    {
        std::lock_guard<std::mutex> lock(mutex);
        released = true;
        changed.notify_all();
    }
    std::mutex mutex;
    std::condition_variable changed;
    std::vector<std::string> order;
    std::promise<void> entered;
    bool released = false;
};

TEST(ExecutionRuntimeTest, InitialExecutionAndParentResumeShareFifoGrantOrder)
{
    using namespace std::chrono_literals;
    for (const bool newTaskFirst : {false, true}) {
        auto executor = std::make_shared<FifoExecutionFixture>();
        auto options = MakeOptions(1, 8, 0ms);
        options.admission = std::make_shared<RuntimeAdmission>(16, 1024);
        std::promise<void> submitted;
        TaskDone childDone;
        options.children.invokeTask = [&](TaskStreamChildRequest, payload::Payload, TaskPayloadReceiverFactory,
                                          TaskDone done) -> WorkflowCancellation {
            childDone = std::move(done);
            submitted.set_value();
            return [] {};
        };
        auto plugin = test_fixture::MakeAbiPlugin(
            test::TestDescriptor(),
            [executor](const dcp_plugin_call& call, dcp_plugin_buffer& output) {
                return executor->Execute(call, output);
            }
        );
        ExecutionRuntime runtime(std::move(plugin), options);
        test::ScopeExit cleanup([&] {
            executor->Release();
            if (childDone) {
                childDone(TaskOutcome::Failed(ExecutionCode::kCancelled, "清理未完成子调用"));
                childDone = {};
            }
            runtime.Stop();
        });
        PluginExecutionBudget parentBudget;
        parentBudget.binding = execution_contract::ExecutionBinding{"parent", "root", "control", "node", "plugin"};
        auto parentCompletion = std::make_shared<std::promise<ExecutionOutcome>>();
        auto parent = parentCompletion->get_future();
        runtime.CalculateAsync(
            PreparedTask(test::MakePluginRequest("parent")), std::move(parentBudget),
            [parentCompletion](auto result) { parentCompletion->set_value(std::move(result)); }
        );
        ASSERT_EQ(submitted.get_future().wait_for(1s), std::future_status::ready);
        auto blocker = StartCalculate(runtime, "block");
        ASSERT_EQ(executor->entered.get_future().wait_for(1s), std::future_status::ready);
        std::future<ExecutionOutcome> before;
        if (newTaskFirst) {
            before = StartCalculate(runtime, "before");
        }
        childDone(TaskOutcome::Failed(ExecutionCode::kExecutionFailed, "子调用完成，允许父任务恢复"));
        childDone = {};
        const auto resumeDeadline = std::chrono::steady_clock::now() + 1s;
        while (runtime.Snapshot().resumeQueued == 0 && std::chrono::steady_clock::now() < resumeDeadline) {
            std::this_thread::sleep_for(1ms);
        }
        ASSERT_EQ(runtime.Snapshot().resumeQueued, 1U);
        if (!newTaskFirst) {
            before = StartCalculate(runtime, "before");
        }
        auto after = StartCalculate(runtime, "after");
        executor->Release();
        ASSERT_EQ(parent.wait_for(1s), std::future_status::ready);
        ASSERT_EQ(blocker.wait_for(1s), std::future_status::ready);
        ASSERT_EQ(before.wait_for(1s), std::future_status::ready);
        ASSERT_EQ(after.wait_for(1s), std::future_status::ready);
        std::lock_guard<std::mutex> lock(executor->mutex);
        const std::vector<std::string> expected = newTaskFirst
                                                      ? std::vector<std::string>{"block", "before", "parent", "after"}
                                                      : std::vector<std::string>{"block", "parent", "before", "after"};
        EXPECT_EQ(executor->order, expected);
    }
}

TEST(ExecutionRuntimeTest, ActivityNonblockingGrantAndReleaseNotificationAllowReentryAndIsolateExceptions)
{
    RuntimeActivity activity(1);
    int notifications = 0;
    activity.SetReleased([&] {
        EXPECT_EQ(activity.Active(), 0U);
        ++notifications;
        throw std::runtime_error("模拟通知异常");
    });
    auto lease = activity.TryAcquire();
    ASSERT_TRUE(lease);
    EXPECT_FALSE(activity.TryAcquire());
    lease.Reset();
    lease.Reset();
    EXPECT_EQ(notifications, 1);
    EXPECT_EQ(activity.Active(), 0U);
}

TEST(ExecutionRuntimeTest, FrozenConfigurationSurvivesOwnerUntilActualExecutionTail)
{
    using namespace std::chrono_literals;
    auto executor = std::make_shared<FakeExecutor>();
    executor->Block();
    auto options = MakeOptions(1, 1, 0ms);
    test_fixture::ConfigureExecution(options, [](auto& configuration) {
        configuration.execution.shutdownTimeout = 10ms;
    });
    std::weak_ptr<const PluginInstanceConfiguration> source = options.configuration;
    auto runtime = std::make_unique<ExecutionRuntime>(RuntimeAbi(executor), options);
    options.configuration.reset();
    test::ScopeExit cleanup([&] { executor->Release(); });
    auto result = StartCalculate(*runtime, "{}");
    ASSERT_TRUE(executor->WaitEntered());
    runtime.reset();
    EXPECT_FALSE(source.expired());
    executor->Release();
    ASSERT_EQ(result.wait_for(1s), std::future_status::ready);
    const auto deadline = std::chrono::steady_clock::now() + 1s;
    while (!source.expired() && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(1ms);
    }
    EXPECT_TRUE(source.expired());
}

TEST(ExecutionRuntimeTest, ExpiredQueuedCaptureMayReenterSnapshotWhileActivityRemainsHeld)
{
    using namespace std::chrono_literals;
    struct Tail
    {
        std::function<void()> release;
        ~Tail() { release(); }
    };
    auto executor = std::make_shared<FakeExecutor>();
    executor->Block();
    auto options = MakeOptions(1, 1, 0ms);
    ExecutionRuntime runtime(RuntimeAbi(executor), options);
    test::ScopeExit cleanup([&] {
        executor->Release();
        runtime.Stop();
    });
    auto first = StartCalculate(runtime, "{}");
    ASSERT_TRUE(executor->WaitEntered());
    for (int iteration = 0; iteration < 8; ++iteration) {
        auto destroyed = std::make_shared<std::promise<void>>();
        auto destruction = destroyed->get_future();
        auto tail = std::make_shared<Tail>();
        tail->release = [&, destroyed] {
            EXPECT_EQ(runtime.Snapshot().active, 1U);
            destroyed->set_value();
        };
        PluginExecutionBudget budget;
        budget.deadline = std::chrono::steady_clock::now() + 5ms;
        budget.stopRequested = [tail] { return false; };
        tail.reset();
        auto completion = std::make_shared<std::promise<ExecutorOutcome>>();
        auto result = completion->get_future();
        runtime.CalculateAsync(
            PreparedTask(test::MakePluginRequest("{}")), std::move(budget),
            [completion](auto outcome) { completion->set_value(std::move(outcome)); }
        );
        ASSERT_EQ(result.wait_for(1s), std::future_status::ready);
        EXPECT_EQ(result.get().Code(), ExecutionCode::kTimeout);
        ASSERT_EQ(destruction.wait_for(1s), std::future_status::ready);
        // 捕获析构发生在会话租约退额前，不能把捕获通知当作下一份会话已经可用。
        const auto releasedBy = std::chrono::steady_clock::now() + 1s;
        while (options.admission->Snapshot().sessions != 1 && std::chrono::steady_clock::now() < releasedBy) {
            std::this_thread::sleep_for(1ms);
        }
        ASSERT_EQ(options.admission->Snapshot().sessions, 1U);
    }
    executor->Release();
    ASSERT_EQ(first.wait_for(1s), std::future_status::ready);
}
}  // namespace dcp::plugin
