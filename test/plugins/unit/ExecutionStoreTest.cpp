/**
 * @file ExecutionStoreTest.cpp
 * @brief Plugin 异步执行存储测试
 */

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>

#include <gtest/gtest.h>

#include "plugins/Execution/ExecutionStore.h"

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
    options.terminalTtl = std::chrono::milliseconds(1);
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

    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    store.CleanupTerminalRecords();
    EXPECT_FALSE(store.Get("job-1").has_value());
}

}  // namespace
}  // namespace dcp
