/** @brief 有界异步派发、预算与停机行为测试 */
#include <atomic>
#include <chrono>
#include <future>
#include <limits>
#include <memory>
#include <stdexcept>
#include <thread>
#include <utility>

#include <gtest/gtest.h>

#include "job/JobExecutor.h"

namespace dcp {
namespace {
using execution_contract::ExecutionCode;
using execution_contract::ExecutionDone;
using execution_contract::ExecutionOutcome;
using namespace std::chrono_literals;

/** @brief 保存真正未完成的异步任务，发起函数立即返回 */
struct Pending
{
    std::promise<ExecutionDone> started;
    JobExecutor::TaskStart Start()
    {
        return [this](ExecutionDone done) { started.set_value(std::move(done)); };
    }
    ExecutionDone Wait() { return started.get_future().get(); }
};
auto IgnoreResult()
{
    return [](ExecutionOutcome) {};
}
auto Succeed()
{
    return [](ExecutionDone done) { done(ExecutionOutcome::Succeeded("{}", "完成")); };
}
void Finish(ExecutionDone& done)
{
    auto completion = std::exchange(done, {});
    completion(ExecutionOutcome::Succeeded("{}", "完成"));
}

TEST(JobExecutorTest, QueueFullRejectsAndStopCancelsQueuedTask)
{
    JobExecutor executor({1, 1});
    ASSERT_TRUE(executor.Start());
    Pending first;
    std::atomic<int> cancelled{0};
    ASSERT_TRUE(executor.TrySubmit(first.Start(), IgnoreResult(), [] {}, 10));
    auto done = first.Wait();
    EXPECT_EQ(1U, executor.InflightTaskCount());
    EXPECT_EQ(0U, executor.QueuedPayloadBytes());
    ASSERT_TRUE(executor.TrySubmit(Succeed(), IgnoreResult(), [&] { ++cancelled; }, 20));
    EXPECT_FALSE(executor.TrySubmit(Succeed(), IgnoreResult(), [] {}, 1));
    executor.Close();
    EXPECT_EQ(1, cancelled.load());
    EXPECT_EQ(0U, executor.QueuedPayloadBytes());
    auto stopped = std::async(std::launch::async, [&] { executor.Stop(); });
    EXPECT_EQ(std::future_status::timeout, stopped.wait_for(20ms));
    Finish(done);
    stopped.get();
    EXPECT_EQ(0U, executor.InflightTaskCount());
    EXPECT_FALSE(executor.TrySubmit(Succeed(), IgnoreResult(), [] {}, 0));
}

TEST(JobExecutorTest, CancellingOneQueuedJobReleasesItsInputWithoutWaitingForRunningJob)
{
    JobExecutor executor({1, 4, 1000});
    ASSERT_TRUE(executor.Start());
    Pending running;
    ASSERT_TRUE(executor.TrySubmit(running.Start(), IgnoreResult(), [] {}, 0, "running"));
    auto done = running.Wait();
    auto input = std::make_shared<int>(42);
    const std::weak_ptr<int> retained = input;
    std::atomic<int> cancelled{0};
    ASSERT_TRUE(executor.TrySubmit(
        [input](ExecutionDone) { ADD_FAILURE() << "取消项不得派发"; }, IgnoreResult(), [&cancelled] { ++cancelled; },
        600, "cancelled"
    ));
    input.reset();
    ASSERT_FALSE(retained.expired());
    EXPECT_TRUE(executor.Cancel("cancelled"));
    EXPECT_EQ(executor.QueuedPayloadBytes(), 0U);
    EXPECT_EQ(executor.InflightTaskCount(), 1U);
    EXPECT_EQ(cancelled.load(), 1);
    EXPECT_TRUE(retained.expired());
    EXPECT_FALSE(executor.Cancel("cancelled"));
    EXPECT_FALSE(executor.Cancel("running"));
    Finish(done);
    executor.Stop();
}

TEST(JobExecutorTest, RejectsQueuedBytesWithoutOverflowAndReleasesOnDequeue)
{
    JobExecutor executor({1, 8, 1000});
    ASSERT_TRUE(executor.Start());
    Pending first;
    ASSERT_TRUE(executor.TrySubmit(first.Start(), IgnoreResult(), [] {}, 0));
    auto done = first.Wait();
    Pending second;
    Pending third;
    ASSERT_TRUE(executor.TrySubmit(second.Start(), IgnoreResult(), [] {}, 600));
    EXPECT_FALSE(executor.TrySubmit(Succeed(), IgnoreResult(), [] {}, 600));
    EXPECT_FALSE(executor.TrySubmit(Succeed(), IgnoreResult(), [] {}, std::numeric_limits<std::size_t>::max()));
    ASSERT_TRUE(executor.TrySubmit(third.Start(), IgnoreResult(), [] {}, 400));
    EXPECT_EQ(1000U, executor.QueuedPayloadBytes());
    EXPECT_FALSE(executor.TrySubmit(Succeed(), IgnoreResult(), [] {}, 1));
    Finish(done);
    done = second.Wait();
    EXPECT_EQ(400U, executor.QueuedPayloadBytes());
    Finish(done);
    done = third.Wait();
    EXPECT_EQ(0U, executor.QueuedPayloadBytes());
    Finish(done);
    executor.Stop();
}

TEST(JobExecutorTest, WindowIsHeldUntilCompletionTailReturns)
{
    JobExecutor executor({1, 2});
    ASSERT_TRUE(executor.Start());
    Pending first;
    Pending second;
    std::promise<void> entered;
    std::promise<void> release;
    auto released = release.get_future().share();
    auto capture = std::make_shared<int>(42);
    const std::weak_ptr<int> retained = capture;
    ASSERT_TRUE(executor.TrySubmit(
        [start = first.Start(), capture](ExecutionDone done) { start(std::move(done)); },
        [&, capture](ExecutionOutcome) {
            entered.set_value();
            released.wait();
        },
        [capture] {}, 0
    ));
    auto done = first.Wait();
    capture.reset();
    ASSERT_TRUE(executor.TrySubmit(second.Start(), IgnoreResult(), [] {}, 0));
    auto secondStarted = second.started.get_future();
    std::thread completing([&] { Finish(done); });
    entered.get_future().wait();
    EXPECT_FALSE(retained.expired());
    EXPECT_EQ(1U, executor.InflightTaskCount());
    EXPECT_EQ(std::future_status::timeout, secondStarted.wait_for(20ms));
    release.set_value();
    completing.join();
    done = secondStarted.get();
    EXPECT_TRUE(retained.expired());
    Finish(done);
    executor.Stop();
}

TEST(JobExecutorTest, ExceptionsConvergeAndExecutorCanRestart)
{
    JobExecutor executor({1, 2});
    ASSERT_TRUE(executor.Start());
    std::promise<ExecutionCode> failed;
    ASSERT_TRUE(executor.TrySubmit(
        [](ExecutionDone) { throw std::runtime_error("模拟发起异常"); },
        [&](ExecutionOutcome result) {
            failed.set_value(result.Code());
            throw std::runtime_error("模拟终态异常");
        },
        [] {}, 0
    ));
    EXPECT_EQ(ExecutionCode::kInternal, failed.get_future().get());
    executor.Stop();
    ASSERT_TRUE(executor.Start());
    std::promise<void> completed;
    ASSERT_TRUE(executor.TrySubmit(Succeed(), [&](ExecutionOutcome) { completed.set_value(); }, [] {}, 0));
    completed.get_future().wait();
    executor.Stop();
}

TEST(JobExecutorTest, InlineCompletionDoesNotLoseWakeupsOrRecurse)
{
    JobExecutor executor({4, 1024});
    ASSERT_TRUE(executor.Start());
    constexpr int COUNT = 1000;
    std::atomic<int> completed{0};
    std::promise<void> allDone;
    for (int index = 0; index < COUNT; ++index) {
        ASSERT_TRUE(executor.TrySubmit(
            Succeed(),
            [&](ExecutionOutcome) {
                if (++completed == COUNT) {
                    allDone.set_value();
                }
            },
            [] {}, 0
        ));
    }
    auto result = allDone.get_future();
    EXPECT_EQ(std::future_status::ready, result.wait_for(5s));
    executor.Stop();
    EXPECT_EQ(COUNT, completed.load());
    EXPECT_EQ(0U, executor.InflightTaskCount());
}

TEST(JobExecutorTest, RejectsInvalidCapacityAndCallbacks)
{
    JobExecutor zeroWindow({0, 1, 1});
    JobExecutor zeroQueue({1, 0, 1});
    JobExecutor zeroBytes({1, 1, 0});
    EXPECT_FALSE(zeroWindow.Start());
    EXPECT_FALSE(zeroQueue.Start());
    EXPECT_FALSE(zeroBytes.Start());
    JobExecutor executor;
    ASSERT_TRUE(executor.Start());
    EXPECT_FALSE(executor.TrySubmit({}, IgnoreResult(), [] {}, 0));
    EXPECT_FALSE(executor.TrySubmit(Succeed(), {}, [] {}, 0));
    EXPECT_FALSE(executor.TrySubmit(Succeed(), IgnoreResult(), {}, 0));
}
TEST(JobExecutorTest, ConcurrentDuplicateCallbacksDeliverCompletionOnce)
{
    JobExecutor executor({1, 2});
    ASSERT_TRUE(executor.Start());
    Pending pending;
    std::atomic<int> count{0};
    ASSERT_TRUE(executor.TrySubmit(pending.Start(), [&](ExecutionOutcome) { ++count; }, [] {}, 0));
    auto done = pending.Wait();
    std::thread first([done] { done(ExecutionOutcome::Succeeded("first")); });
    std::thread second([done] { done(ExecutionOutcome::Succeeded("second")); });
    first.join();
    second.join();
    done = {};
    executor.Stop();
    EXPECT_EQ(count.load(), 1);
    EXPECT_EQ(executor.InflightTaskCount(), 0U);
}
TEST(JobExecutorTest, ExceptionAfterInlineCompletionDoesNotDeliverSecondCompletion)
{
    JobExecutor executor({1, 2});
    ASSERT_TRUE(executor.Start());
    std::atomic<int> count{0};
    std::promise<void> completed;
    ASSERT_TRUE(executor.TrySubmit(
        [](ExecutionDone done) {
            done(ExecutionOutcome::Succeeded("bytes"));
            throw std::runtime_error("完成后发起函数异常");
        },
        [&](ExecutionOutcome) {
            ++count;
            completed.set_value();
        },
        [] {}, 0
    ));
    completed.get_future().wait();
    executor.Stop();
    EXPECT_EQ(count.load(), 1);
}
}  // namespace
}  // namespace dcp
