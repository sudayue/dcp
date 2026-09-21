/**
 * @file JobExecutorTest.cpp
 * @brief Master 有界异步 Job 执行器测试
 */

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <mutex>
#include <stdexcept>
#include <thread>

#include <gtest/gtest.h>

#include "Job/JobExecutor.h"

namespace dcp {
namespace {

TEST(JobExecutorTest, QueueFullRejectsAndStopCancelsQueuedTask)
{
    JobExecutor executor({1, 1});
    ASSERT_TRUE(executor.Start());

    std::mutex mutex;
    std::condition_variable condition;
    bool firstStarted = false;
    bool releaseFirst = false;
    std::atomic<int> executed{0};
    std::atomic<int> cancelled{0};
    ASSERT_TRUE(executor.TrySubmit(
        [&]() {
            std::unique_lock<std::mutex> lock(mutex);
            firstStarted = true;
            condition.notify_all();
            condition.wait(lock, [&]() { return releaseFirst; });
            executed.fetch_add(1, std::memory_order_relaxed);
        },
        [&]() { cancelled.fetch_add(1, std::memory_order_relaxed); }, 0));
    {
        std::unique_lock<std::mutex> lock(mutex);
        ASSERT_TRUE(condition.wait_for(lock, std::chrono::seconds(1), [&]() { return firstStarted; }));
    }
    ASSERT_TRUE(executor.TrySubmit([&]() { executed.fetch_add(1, std::memory_order_relaxed); },
                                   [&]() { cancelled.fetch_add(1, std::memory_order_relaxed); }, 0));
    EXPECT_FALSE(executor.TrySubmit([&]() { executed.fetch_add(1, std::memory_order_relaxed); },
                                    [&]() { cancelled.fetch_add(1, std::memory_order_relaxed); }, 0));

    std::thread stopper([&]() { executor.Stop(); });
    for (int attempt = 0; attempt < 100 && cancelled.load(std::memory_order_relaxed) == 0; ++attempt) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    EXPECT_EQ(1, cancelled.load(std::memory_order_relaxed));
    {
        std::lock_guard<std::mutex> lock(mutex);
        releaseFirst = true;
    }
    condition.notify_all();
    stopper.join();

    EXPECT_EQ(1, executed.load(std::memory_order_relaxed));
    EXPECT_FALSE(executor.TrySubmit([]() {}, []() {}, 0));
}

TEST(JobExecutorTest, CallbackExceptionDoesNotTerminateWorkerAndExecutorCanRestart)
{
    JobExecutor executor({1, 2});
    ASSERT_TRUE(executor.Start());
    std::atomic<int> completed{0};
    ASSERT_TRUE(executor.TrySubmit([]() { throw std::runtime_error("模拟任务异常"); }, []() {}, 0));
    ASSERT_TRUE(executor.TrySubmit([&]() { completed.fetch_add(1, std::memory_order_release); }, []() {}, 0));
    for (int attempt = 0; attempt < 100 && completed.load(std::memory_order_acquire) == 0; ++attempt) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    executor.Stop();
    EXPECT_EQ(1, completed.load(std::memory_order_acquire));

    ASSERT_TRUE(executor.Start());
    ASSERT_TRUE(executor.TrySubmit([&]() { completed.fetch_add(1, std::memory_order_release); }, []() {}, 0));
    for (int attempt = 0; attempt < 100 && completed.load(std::memory_order_acquire) == 1; ++attempt) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    executor.Stop();
    EXPECT_EQ(2, completed.load(std::memory_order_acquire));
}

/** @brief 字节预算配置：条数容量充足，使字节成为唯一约束 */
JobExecutorOptions ByteBudgetOptions(std::size_t queueMaxPayloadBytes)
{
    JobExecutorOptions options;
    options.workerThreads = 1;
    options.queueCapacity = 8;
    options.queueMaxPayloadBytes = queueMaxPayloadBytes;
    return options;
}

TEST(JobExecutorTest, ZeroByteBudgetPreventsStart)
{
    JobExecutor executor(ByteBudgetOptions(0));
    EXPECT_FALSE(executor.Start());
}

TEST(JobExecutorTest, RejectsWhenQueuedBytesExceedBudget)
{
    JobExecutor executor(ByteBudgetOptions(1000));
    ASSERT_TRUE(executor.Start());

    // 占住唯一执行线程，使后续任务停留在队列中，便于观察排队字节
    std::mutex mutex;
    std::condition_variable condition;
    bool blockerStarted = false;
    bool releaseBlocker = false;
    ASSERT_TRUE(executor.TrySubmit(
        [&]() {
            std::unique_lock<std::mutex> lock(mutex);
            blockerStarted = true;
            condition.notify_all();
            condition.wait(lock, [&]() { return releaseBlocker; });
        },
        []() {}, 0));
    {
        std::unique_lock<std::mutex> lock(mutex);
        ASSERT_TRUE(condition.wait_for(lock, std::chrono::seconds(5), [&]() { return blockerStarted; }));
    }

    // 600 + 600 > 1000：第二条因字节预算被拒，尽管条数容量仍剩 6 个
    EXPECT_TRUE(executor.TrySubmit([]() {}, []() {}, 600));
    EXPECT_EQ(600U, executor.QueuedPayloadBytes());
    EXPECT_FALSE(executor.TrySubmit([]() {}, []() {}, 600));
    EXPECT_EQ(600U, executor.QueuedPayloadBytes());
    // 400 恰好补足余量：预算为闭区间（累计 <= 上限即接受）
    EXPECT_TRUE(executor.TrySubmit([]() {}, []() {}, 400));
    EXPECT_EQ(1000U, executor.QueuedPayloadBytes());
    EXPECT_EQ(2U, executor.QueuedTaskCount());
    // 已满：即使 1 字节也拒绝
    EXPECT_FALSE(executor.TrySubmit([]() {}, []() {}, 1));

    {
        std::lock_guard<std::mutex> lock(mutex);
        releaseBlocker = true;
    }
    condition.notify_all();
    executor.Stop();
    EXPECT_EQ(0U, executor.QueuedPayloadBytes());
    EXPECT_EQ(0U, executor.QueuedTaskCount());
}

TEST(JobExecutorTest, DequeuingReleasesPayloadBudget)
{
    JobExecutor executor(ByteBudgetOptions(1000));
    ASSERT_TRUE(executor.Start());

    std::mutex mutex;
    std::condition_variable condition;
    bool blockerStarted = false;
    bool releaseBlocker = false;
    std::atomic<int> executed{0};
    std::atomic<int> cancelled{0};
    ASSERT_TRUE(executor.TrySubmit(
        [&]() {
            std::unique_lock<std::mutex> lock(mutex);
            blockerStarted = true;
            condition.notify_all();
            condition.wait(lock, [&]() { return releaseBlocker; });
        },
        []() {}, 0));
    {
        std::unique_lock<std::mutex> lock(mutex);
        ASSERT_TRUE(condition.wait_for(lock, std::chrono::seconds(5), [&]() { return blockerStarted; }));
    }

    ASSERT_TRUE(executor.TrySubmit([&]() { executed.fetch_add(1, std::memory_order_release); },
                                   [&]() { cancelled.fetch_add(1, std::memory_order_relaxed); }, 300));
    ASSERT_TRUE(executor.TrySubmit([&]() { executed.fetch_add(1, std::memory_order_release); },
                                   [&]() { cancelled.fetch_add(1, std::memory_order_relaxed); }, 700));
    EXPECT_EQ(1000U, executor.QueuedPayloadBytes());

    {
        std::lock_guard<std::mutex> lock(mutex);
        releaseBlocker = true;
    }
    condition.notify_all();
    // 出队路径：两个任务被执行，字节占用随之结算归零，且不走 cancel
    for (int attempt = 0; attempt < 500 && executed.load(std::memory_order_acquire) < 2; ++attempt) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    EXPECT_EQ(2, executed.load(std::memory_order_acquire));
    EXPECT_EQ(0U, executor.QueuedPayloadBytes());
    EXPECT_EQ(0, cancelled.load(std::memory_order_relaxed));

    executor.Stop();
    EXPECT_EQ(0U, executor.QueuedPayloadBytes());
}

TEST(JobExecutorTest, StopCancelsQueuedTasksAndReleasesPayloadBudget)
{
    JobExecutor executor(ByteBudgetOptions(1000));
    ASSERT_TRUE(executor.Start());

    std::mutex mutex;
    std::condition_variable condition;
    bool blockerStarted = false;
    bool releaseBlocker = false;
    std::atomic<int> cancelled{0};
    ASSERT_TRUE(executor.TrySubmit(
        [&]() {
            std::unique_lock<std::mutex> lock(mutex);
            blockerStarted = true;
            condition.notify_all();
            condition.wait(lock, [&]() { return releaseBlocker; });
        },
        []() {}, 0));
    {
        std::unique_lock<std::mutex> lock(mutex);
        ASSERT_TRUE(condition.wait_for(lock, std::chrono::seconds(5), [&]() { return blockerStarted; }));
    }

    ASSERT_TRUE(executor.TrySubmit([]() {}, [&]() { cancelled.fetch_add(1, std::memory_order_relaxed); }, 300));
    ASSERT_TRUE(executor.TrySubmit([]() {}, [&]() { cancelled.fetch_add(1, std::memory_order_relaxed); }, 700));
    EXPECT_EQ(1000U, executor.QueuedPayloadBytes());
    EXPECT_EQ(2U, executor.QueuedTaskCount());

    // 取消路径：blocker 仍未释放，Stop 将两个排队任务 swap 出并回调 cancel，预算归零
    std::thread stopper([&]() { executor.Stop(); });
    for (int attempt = 0; attempt < 500 && cancelled.load(std::memory_order_relaxed) < 2; ++attempt) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    EXPECT_EQ(2, cancelled.load(std::memory_order_relaxed));
    EXPECT_EQ(0U, executor.QueuedPayloadBytes());

    {
        std::lock_guard<std::mutex> lock(mutex);
        releaseBlocker = true;
    }
    condition.notify_all();
    stopper.join();
    EXPECT_EQ(0U, executor.QueuedPayloadBytes());
    EXPECT_EQ(0U, executor.QueuedTaskCount());
}

}  // namespace
}  // namespace dcp
