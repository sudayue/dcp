/**
 * @file JobExecutorTest.cpp
 * @brief Master 有界异步 Job 执行器测试
 */

#include <atomic>
#include <chrono>
#include <condition_variable>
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
        [&]() { cancelled.fetch_add(1, std::memory_order_relaxed); }));
    {
        std::unique_lock<std::mutex> lock(mutex);
        ASSERT_TRUE(condition.wait_for(lock, std::chrono::seconds(1), [&]() { return firstStarted; }));
    }
    ASSERT_TRUE(executor.TrySubmit([&]() { executed.fetch_add(1, std::memory_order_relaxed); },
                                   [&]() { cancelled.fetch_add(1, std::memory_order_relaxed); }));
    EXPECT_FALSE(executor.TrySubmit([&]() { executed.fetch_add(1, std::memory_order_relaxed); },
                                    [&]() { cancelled.fetch_add(1, std::memory_order_relaxed); }));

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
    EXPECT_FALSE(executor.TrySubmit([]() {}, []() {}));
}

TEST(JobExecutorTest, CallbackExceptionDoesNotTerminateWorkerAndExecutorCanRestart)
{
    JobExecutor executor({1, 2});
    ASSERT_TRUE(executor.Start());
    std::atomic<int> completed{0};
    ASSERT_TRUE(executor.TrySubmit([]() { throw std::runtime_error("模拟任务异常"); }, []() {}));
    ASSERT_TRUE(executor.TrySubmit([&]() { completed.fetch_add(1, std::memory_order_release); }, []() {}));
    for (int attempt = 0; attempt < 100 && completed.load(std::memory_order_acquire) == 0; ++attempt) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    executor.Stop();
    EXPECT_EQ(1, completed.load(std::memory_order_acquire));

    ASSERT_TRUE(executor.Start());
    ASSERT_TRUE(executor.TrySubmit([&]() { completed.fetch_add(1, std::memory_order_release); }, []() {}));
    for (int attempt = 0; attempt < 100 && completed.load(std::memory_order_acquire) == 1; ++attempt) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    executor.Stop();
    EXPECT_EQ(2, completed.load(std::memory_order_acquire));
}

}  // namespace
}  // namespace dcp
