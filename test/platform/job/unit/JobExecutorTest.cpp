/** @brief 有界等待、容量事件派发及真实尾部排空行为。 */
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
#include "support/ExecutionResultTestSupport.h"
#include "support/NativeTaskTestSupport.h"

namespace dcp {
namespace {
using execution_contract::ExecutionCode;
using namespace std::chrono_literals;

struct Pending
{
    std::promise<TaskDone> started;
    JobExecutor::TaskStart Start()
    {
        return [this](TaskDone done) {
            started.set_value(std::move(done));
            return true;
        };
    }
    TaskDone Wait() { return started.get_future().get(); }
};
auto IgnoreResult()
{
    return [](TaskOutcome) {};
}
auto Succeed()
{
    return [](TaskDone done) {
        done(test::DeliverTaskResult(test::Succeeded("{}", "完成")));
        return true;
    };
}
void Finish(TaskDone& done)
{
    auto completion = std::exchange(done, {});
    completion(test::DeliverTaskResult(test::Succeeded("{}", "完成")));
}

TEST(JobExecutorTest, DeferredTasksRetainBoundedInputAndCloseCancelsThem)
{
    JobExecutor executor({2, 1000});
    ASSERT_TRUE(executor.Start());
    std::promise<void> attempted;
    std::atomic<int> attempts{0};
    std::atomic<int> cancelled{0};
    ASSERT_TRUE(executor.TrySubmit(
        [&](TaskDone) {
            if (++attempts == 1) {
                attempted.set_value();
            }
            return false;
        },
        IgnoreResult(), [&] { ++cancelled; }, 600
    ));
    attempted.get_future().wait();
    ASSERT_TRUE(executor.TrySubmit([](TaskDone) { return false; }, IgnoreResult(), [&] { ++cancelled; }, 400));
    EXPECT_FALSE(executor.TrySubmit(Succeed(), IgnoreResult(), [] {}, 1));
    EXPECT_FALSE(executor.TrySubmit(Succeed(), IgnoreResult(), [] {}, std::numeric_limits<std::size_t>::max()));
    EXPECT_EQ(executor.QueuedTaskCount(), 2U);
    EXPECT_EQ(executor.QueuedPayloadSize(), 1000U);
    executor.Stop();
    EXPECT_EQ(cancelled.load(), 2);
    EXPECT_EQ(executor.QueuedTaskCount(), 0U);
    EXPECT_EQ(executor.QueuedPayloadSize(), 0U);
    EXPECT_FALSE(executor.TrySubmit(Succeed(), IgnoreResult(), [] {}, 0));
}

TEST(JobExecutorTest, BusyTargetDoesNotBlockOtherTargetsAndDoesNotSpin)
{
    JobExecutor executor({4, 1000});
    ASSERT_TRUE(executor.Start());
    std::atomic<int> attempts{0};
    ASSERT_TRUE(executor.TrySubmit(
        [&](TaskDone) {
            ++attempts;
            return false;
        },
        IgnoreResult(), [] {}, 600
    ));
    Pending ready;
    ASSERT_TRUE(executor.TrySubmit(ready.Start(), IgnoreResult(), [] {}, 100));
    auto done = ready.Wait();
    EXPECT_EQ(executor.QueuedPayloadSize(), 600U);
    // 事件到达可多扫描一轮；没有后续容量事件时，待调度项不能持续重试。
    std::this_thread::sleep_for(20ms);
    const auto stable = attempts.load();
    std::this_thread::sleep_for(20ms);
    EXPECT_EQ(attempts.load(), stable);
    EXPECT_LT(stable, 5);
    Finish(done);
    executor.Stop();
}

TEST(JobExecutorTest, WakeDuringDeferredAttemptIsNotLost)
{
    JobExecutor executor({2, 1000});
    ASSERT_TRUE(executor.Start());
    std::promise<void> attempted;
    std::promise<void> release;
    const auto released = release.get_future().share();
    std::promise<TaskDone> started;
    std::atomic<int> attempts{0};
    ASSERT_TRUE(executor.TrySubmit(
        [&](TaskDone done) {
            if (++attempts == 1) {
                attempted.set_value();
                released.wait();
                return false;
            }
            started.set_value(std::move(done));
            return true;
        },
        IgnoreResult(), [] {}, 600
    ));
    attempted.get_future().wait();
    EXPECT_EQ(executor.QueuedPayloadSize(), 600U);
    executor.Wake();
    release.set_value();
    auto result = started.get_future();
    ASSERT_EQ(result.wait_for(2s), std::future_status::ready);
    auto done = result.get();
    EXPECT_EQ(attempts.load(), 2);
    Finish(done);
    executor.Stop();
}

TEST(JobExecutorTest, CancellingDeferredJobReleasesInputWithoutWaitingForRunningJob)
{
    JobExecutor executor({4, 1000});
    ASSERT_TRUE(executor.Start());
    Pending running;
    ASSERT_TRUE(executor.TrySubmit(running.Start(), IgnoreResult(), [] {}, 0, "running"));
    auto done = running.Wait();
    auto input = std::make_shared<int>(42);
    const std::weak_ptr<int> retained = input;
    std::atomic<int> cancelled{0};
    ASSERT_TRUE(
        executor.TrySubmit([input](TaskDone) { return false; }, IgnoreResult(), [&] { ++cancelled; }, 600, "cancelled")
    );
    input.reset();
    ASSERT_FALSE(retained.expired());
    EXPECT_TRUE(executor.Cancel("cancelled"));
    // 若正处于短暂尝试中，取消在返回时完成；Stop 同样必须等这个尾部。
    executor.Close();
    Finish(done);
    executor.Stop();
    EXPECT_EQ(executor.QueuedPayloadSize(), 0U);
    EXPECT_EQ(cancelled.load(), 1);
    EXPECT_TRUE(retained.expired());
    EXPECT_FALSE(executor.Cancel("cancelled"));
    EXPECT_FALSE(executor.Cancel("running"));
}

TEST(JobExecutorTest, CancellationDuringAttemptDoesNotRequeueDeferredInput)
{
    JobExecutor executor({1, 1000});
    ASSERT_TRUE(executor.Start());
    std::promise<void> attempted;
    std::promise<void> release;
    const auto released = release.get_future().share();
    std::promise<void> cancelled;
    std::atomic<int> attempts{0};
    ASSERT_TRUE(executor.TrySubmit(
        [&](TaskDone) {
            ++attempts;
            attempted.set_value();
            released.wait();
            return false;
        },
        IgnoreResult(), [&] { cancelled.set_value(); }, 600, "pending"
    ));
    attempted.get_future().wait();
    EXPECT_TRUE(executor.Cancel("pending"));
    executor.Wake();
    release.set_value();
    cancelled.get_future().wait();
    executor.Stop();
    EXPECT_EQ(executor.QueuedTaskCount(), 0U);
    EXPECT_EQ(executor.QueuedPayloadSize(), 0U);
    EXPECT_EQ(attempts.load(), 1);
}

TEST(JobExecutorTest, StopTracksCompletionTailWithoutRestrictingOtherTasks)
{
    JobExecutor executor({2, 1000});
    ASSERT_TRUE(executor.Start());
    Pending first;
    Pending second;
    std::promise<void> entered;
    std::promise<void> release;
    const auto released = release.get_future().share();
    auto capture = std::make_shared<int>(42);
    const std::weak_ptr<int> retained = capture;
    ASSERT_TRUE(executor.TrySubmit(
        [start = first.Start(), capture](TaskDone done) { return start(std::move(done)); },
        [&, capture](TaskOutcome) {
            entered.set_value();
            released.wait();
        },
        [capture] {}, 0
    ));
    auto firstDone = first.Wait();
    capture.reset();
    std::thread completing([&] { Finish(firstDone); });
    entered.get_future().wait();
    ASSERT_TRUE(executor.TrySubmit(second.Start(), IgnoreResult(), [] {}, 0));
    auto secondDone = second.Wait();
    EXPECT_FALSE(retained.expired());
    EXPECT_EQ(executor.InflightTaskCount(), 2U);
    Finish(secondDone);
    auto stopped = std::async(std::launch::async, [&] { executor.Stop(); });
    EXPECT_EQ(stopped.wait_for(20ms), std::future_status::timeout);
    release.set_value();
    completing.join();
    stopped.get();
    EXPECT_TRUE(retained.expired());
    EXPECT_EQ(executor.InflightTaskCount(), 0U);
}

TEST(JobExecutorTest, CloseWaitsForAttemptBeforeDeclaringDrain)
{
    JobExecutor executor({1, 1000});
    ASSERT_TRUE(executor.Start());
    std::promise<void> attempted;
    std::promise<void> release;
    const auto released = release.get_future().share();
    std::atomic<int> cancelled{0};
    ASSERT_TRUE(executor.TrySubmit(
        [&](TaskDone) {
            attempted.set_value();
            released.wait();
            return false;
        },
        IgnoreResult(), [&] { ++cancelled; }, 600
    ));
    attempted.get_future().wait();
    auto stopped = std::async(std::launch::async, [&] { executor.Stop(); });
    EXPECT_EQ(stopped.wait_for(20ms), std::future_status::timeout);
    release.set_value();
    stopped.get();
    EXPECT_EQ(cancelled.load(), 1);
    EXPECT_EQ(executor.QueuedPayloadSize(), 0U);
}

TEST(JobExecutorTest, ExceptionsConvergeAndExecutorCanRestart)
{
    JobExecutor executor({2, 1000});
    ASSERT_TRUE(executor.Start());
    std::promise<ExecutionCode> failed;
    ASSERT_TRUE(executor.TrySubmit(
        [](TaskDone) -> bool { throw std::runtime_error("模拟发起异常"); },
        [&](TaskOutcome result) {
            failed.set_value(result.Code());
            throw std::runtime_error("模拟终态异常");
        },
        [] {}, 0
    ));
    EXPECT_EQ(failed.get_future().get(), ExecutionCode::kInternal);
    executor.Stop();
    ASSERT_TRUE(executor.Start());
    std::promise<void> completed;
    ASSERT_TRUE(executor.TrySubmit(Succeed(), [&](TaskOutcome) { completed.set_value(); }, [] {}, 0));
    completed.get_future().wait();
    executor.Stop();
}

TEST(JobExecutorTest, InlineCompletionDoesNotLoseWakeupsOrRecurse)
{
    JobExecutor executor({1024, 1000});
    ASSERT_TRUE(executor.Start());
    constexpr int kCount = 1000;
    std::atomic<int> completed{0};
    std::promise<void> allDone;
    for (int index = 0; index < kCount; ++index) {
        ASSERT_TRUE(executor.TrySubmit(
            Succeed(),
            [&](TaskOutcome) {
                if (++completed == kCount) {
                    allDone.set_value();
                }
            },
            [] {}, 0
        ));
    }
    auto result = allDone.get_future();
    EXPECT_EQ(result.wait_for(5s), std::future_status::ready);
    executor.Stop();
    EXPECT_EQ(completed.load(), kCount);
    EXPECT_EQ(executor.InflightTaskCount(), 0U);
}

TEST(JobExecutorTest, RejectsInvalidCapacityAndCallbacks)
{
    JobExecutor zeroQueue({0, 1});
    JobExecutor zeroBytes({1, 0});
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
    JobExecutor executor({2, 1000});
    ASSERT_TRUE(executor.Start());
    Pending pending;
    std::atomic<int> count{0};
    ASSERT_TRUE(executor.TrySubmit(pending.Start(), [&](TaskOutcome) { ++count; }, [] {}, 0));
    auto done = pending.Wait();
    std::thread first([done] { done(test::DeliverTaskResult(test::Succeeded("first"))); });
    std::thread second([done] { done(test::DeliverTaskResult(test::Succeeded("second"))); });
    first.join();
    second.join();
    done = {};
    executor.Stop();
    EXPECT_EQ(count.load(), 1);
    EXPECT_EQ(executor.InflightTaskCount(), 0U);
}

TEST(JobExecutorTest, ExceptionAfterInlineCompletionDoesNotDeliverSecondCompletion)
{
    JobExecutor executor({2, 1000});
    ASSERT_TRUE(executor.Start());
    std::atomic<int> count{0};
    std::promise<void> completed;
    ASSERT_TRUE(executor.TrySubmit(
        [](TaskDone done) -> bool {
            done(test::DeliverTaskResult(test::Succeeded("bytes")));
            throw std::runtime_error("完成后发起函数异常");
        },
        [&](TaskOutcome) {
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
