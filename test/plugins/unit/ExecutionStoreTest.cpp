/**
 * @file ExecutionStoreTest.cpp
 * @brief Plugin 异步执行存储测试
 */

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>

#include <gtest/gtest.h>

#include "plugins/Core/Execution/ExecutionStore.h"

namespace dcp {
namespace {

template <typename TPredicate>
bool WaitUntil(TPredicate predicate, std::chrono::milliseconds timeout)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        if (predicate()) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return predicate();
}

ExecutionOutcome SuccessfulOutcome()
{
    ExecutionOutcome outcome;
    outcome.success = true;
    (*outcome.result.mutable_fields())["accepted"].set_bool_value(true);
    return outcome;
}

TEST(ExecutionStoreTest, RepeatedStartWithSamePayloadExecutesOnce)
{
    std::atomic<int> executionCount{0};
    ExecutionStore store({}, [&executionCount](const std::string&, const std::string&) {
        executionCount.fetch_add(1);
        return SuccessfulOutcome();
    });

    EXPECT_EQ(store.Start("job-1", R"({"value":1})").status, ExecutionStartStatus::kStarted);
    EXPECT_EQ(store.Start("job-1", R"({"value":1})").status, ExecutionStartStatus::kExisting);
    ASSERT_TRUE(WaitUntil(
        [&store]() {
            const auto snapshot = store.Get("job-1");
            return snapshot.has_value() && snapshot->state == ExecutionState::kSucceeded;
        },
        std::chrono::seconds(1)));
    EXPECT_EQ(executionCount.load(), 1);
}

TEST(ExecutionStoreTest, RepeatedStartWithDifferentPayloadReturnsConflict)
{
    ExecutionStore store({}, [](const std::string&, const std::string&) { return SuccessfulOutcome(); });

    EXPECT_EQ(store.Start("job-1", R"({"value":1})").status, ExecutionStartStatus::kStarted);
    EXPECT_EQ(store.Start("job-1", R"({"value":2})").status, ExecutionStartStatus::kConflict);
}

TEST(ExecutionStoreTest, RejectsInvalidPayloadAndFullQueue)
{
    std::mutex executionMutex;
    std::condition_variable executionCondition;
    bool mayFinish = false;
    ExecutionStoreOptions options;
    options.maxConcurrency = 1;
    options.maxQueueDepth = 1;
    ExecutionStore store(options, [&](const std::string&, const std::string&) {
        std::unique_lock<std::mutex> lock(executionMutex);
        executionCondition.wait(lock, [&mayFinish]() { return mayFinish; });
        return SuccessfulOutcome();
    });

    EXPECT_EQ(store.Start("invalid", "[]").status, ExecutionStartStatus::kInvalid);
    EXPECT_EQ(store.Start("job-1", "{}").status, ExecutionStartStatus::kStarted);
    ASSERT_TRUE(WaitUntil(
        [&store]() {
            const auto snapshot = store.Get("job-1");
            return snapshot.has_value() && snapshot->state == ExecutionState::kRunning;
        },
        std::chrono::seconds(1)));
    EXPECT_EQ(store.Start("job-2", "{}").status, ExecutionStartStatus::kStarted);
    EXPECT_EQ(store.Start("job-3", "{}").status, ExecutionStartStatus::kQueueFull);

    {
        std::lock_guard<std::mutex> lock(executionMutex);
        mayFinish = true;
    }
    executionCondition.notify_all();
}

TEST(ExecutionStoreTest, PreservesFailureAndCleansExpiredTerminalRecord)
{
    ExecutionStoreOptions options;
    options.terminalTtl = std::chrono::milliseconds(50);
    ExecutionStore store(options, [](const std::string&, const std::string&) {
        ExecutionOutcome outcome;
        outcome.errorMessage = "算法失败";
        return outcome;
    });

    ASSERT_EQ(store.Start("job-1", "{}").status, ExecutionStartStatus::kStarted);
    ASSERT_TRUE(WaitUntil(
        [&store]() {
            const auto snapshot = store.Get("job-1");
            return snapshot.has_value() && snapshot->state == ExecutionState::kFailed;
        },
        std::chrono::seconds(1)));
    ASSERT_EQ(store.Get("job-1")->errorMessage, "算法失败");

    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    EXPECT_FALSE(store.Get("job-1").has_value());
}

TEST(ExecutionStoreTest, ShutdownRejectsNewStarts)
{
    ExecutionStore store({}, [](const std::string&, const std::string&) { return SuccessfulOutcome(); });

    store.Shutdown();
    EXPECT_EQ(store.Start("job-1", "{}").status, ExecutionStartStatus::kInvalid);
}

TEST(ExecutionStoreTest, ShutdownDrainsPendingTasks)
{
    ExecutionStoreOptions options;
    options.maxConcurrency = 1;
    options.maxQueueDepth = 2;
    std::atomic<int> executionCount{0};
    ExecutionStore store(options, [&executionCount](const std::string&, const std::string&) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        executionCount.fetch_add(1);
        return SuccessfulOutcome();
    });

    ASSERT_EQ(store.Start("job-1", "{}").status, ExecutionStartStatus::kStarted);
    ASSERT_EQ(store.Start("job-2", "{}").status, ExecutionStartStatus::kStarted);
    ASSERT_EQ(store.Start("job-3", "{}").status, ExecutionStartStatus::kStarted);

    store.Shutdown();

    EXPECT_EQ(executionCount.load(), 3);
    EXPECT_EQ(store.Get("job-1")->state, ExecutionState::kSucceeded);
    EXPECT_EQ(store.Get("job-2")->state, ExecutionState::kSucceeded);
    EXPECT_EQ(store.Get("job-3")->state, ExecutionState::kSucceeded);
}

TEST(ExecutionStoreTest, ShutdownWaitsForRunningTask)
{
    std::mutex executionMutex;
    std::condition_variable executionCondition;
    bool mayFinish = false;
    ExecutionStore store({}, [&](const std::string&, const std::string&) {
        std::unique_lock<std::mutex> lock(executionMutex);
        executionCondition.wait(lock, [&mayFinish]() { return mayFinish; });
        return SuccessfulOutcome();
    });

    ASSERT_EQ(store.Start("job-1", "{}").status, ExecutionStartStatus::kStarted);
    ASSERT_TRUE(WaitUntil(
        [&store]() {
            const auto snapshot = store.Get("job-1");
            return snapshot.has_value() && snapshot->state == ExecutionState::kRunning;
        },
        std::chrono::seconds(1)));

    std::atomic<bool> shutdownReturned{false};
    std::thread shutdownThread([&]() {
        store.Shutdown();
        shutdownReturned.store(true);
    });
    // job-1 仍在运行（未释放）时，Shutdown 应阻塞等待而非中止
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    EXPECT_FALSE(shutdownReturned.load());

    {
        std::lock_guard<std::mutex> lock(executionMutex);
        mayFinish = true;
    }
    executionCondition.notify_all();
    shutdownThread.join();
    EXPECT_TRUE(shutdownReturned.load());
    EXPECT_EQ(store.Get("job-1")->state, ExecutionState::kSucceeded);
}

TEST(ExecutionStoreTest, RepeatedShutdownIsSafe)
{
    ExecutionStore store({}, [](const std::string&, const std::string&) { return SuccessfulOutcome(); });

    store.Shutdown();
    store.Shutdown();
    EXPECT_EQ(store.Start("job-1", "{}").status, ExecutionStartStatus::kInvalid);
}

TEST(ExecutionStoreTest, ExceptionReleasesConcurrency)
{
    ExecutionStoreOptions options;
    options.maxConcurrency = 1;
    options.maxQueueDepth = 0;
    ExecutionStore store(options, [](const std::string&, const std::string&) -> ExecutionOutcome {
        throw std::runtime_error("执行异常");
    });

    ASSERT_EQ(store.Start("job-1", "{}").status, ExecutionStartStatus::kStarted);
    ASSERT_TRUE(WaitUntil(
        [&store]() {
            const auto snapshot = store.Get("job-1");
            return snapshot.has_value() && snapshot->state == ExecutionState::kFailed;
        },
        std::chrono::seconds(1)));

    // 异常后容量已释放，job-2 可再次启动而非 QueueFull
    EXPECT_EQ(store.Start("job-2", "{}").status, ExecutionStartStatus::kStarted);
    store.Shutdown();
}

}  // namespace
}  // namespace dcp
