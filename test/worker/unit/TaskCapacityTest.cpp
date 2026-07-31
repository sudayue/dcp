/**
 * @file TaskCapacityTest.cpp
 * @brief Worker 共享执行容量单元测试
 */

#include <atomic>
#include <optional>
#include <stdexcept>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "Task/TaskCapacity.h"

namespace dcp {
namespace {

TEST(TaskCapacityTest, AcquireAndReleaseEachAdvanceGenerationAndNotifyOnce)
{
    TaskCapacity capacity(2);
    std::vector<LoadSnapshot> notifications;
    capacity.SetChangedCallback([&notifications](const LoadSnapshot& snapshot) { notifications.push_back(snapshot); });

    std::optional<ExecutionPermit> permit = capacity.TryAcquire();
    ASSERT_TRUE(permit.has_value());
    permit.reset();

    ASSERT_EQ(2U, notifications.size());
    EXPECT_EQ(1U, notifications[0].activeTasks);
    EXPECT_EQ(1U, notifications[0].sourceGeneration);
    EXPECT_EQ(0U, notifications[1].activeTasks);
    EXPECT_EQ(2U, notifications[1].sourceGeneration);
}

TEST(TaskCapacityTest, CloseRejectsNewPermitsButExistingPermitCanRelease)
{
    TaskCapacity capacity(1);
    std::optional<ExecutionPermit> permit = capacity.TryAcquire();
    ASSERT_TRUE(permit.has_value());

    capacity.Close();
    EXPECT_FALSE(capacity.TryAcquire().has_value());
    permit.reset();
    EXPECT_EQ(0U, capacity.Capture().activeTasks);
}

TEST(TaskCapacityTest, ChangedCallbackThrowingDoesNotPropagateFromAcquireOrRelease)
{
    TaskCapacity capacity(1);
    capacity.SetChangedCallback([](const LoadSnapshot&) { throw std::runtime_error("callback boom"); });

    std::optional<ExecutionPermit> permit;
    EXPECT_NO_THROW(permit = capacity.TryAcquire());
    ASSERT_TRUE(permit.has_value());
    EXPECT_NO_THROW(permit.reset());
    EXPECT_EQ(0U, capacity.Capture().activeTasks);
}

TEST(TaskCapacityTest, ConcurrentAcquisitionNeverExceedsConfiguredMaximum)
{
    constexpr std::size_t kMaxTasks = 4;
    constexpr int kThreadCount = 32;
    TaskCapacity capacity(kMaxTasks);
    std::atomic<std::size_t> observedMaximum{0};
    std::atomic<bool> releasePermits{false};
    std::vector<std::thread> threads;
    threads.reserve(kThreadCount);

    for (int index = 0; index < kThreadCount; ++index) {
        threads.emplace_back([&]() {
            std::optional<ExecutionPermit> permit = capacity.TryAcquire();
            if (!permit.has_value()) {
                return;
            }
            std::size_t observed = observedMaximum.load(std::memory_order_relaxed);
            const std::size_t active = capacity.Capture().activeTasks;
            while (observed < active && !observedMaximum.compare_exchange_weak(observed, active)) {
            }
            while (!releasePermits.load(std::memory_order_acquire)) {
                std::this_thread::yield();
            }
        });
    }
    while (capacity.Capture().activeTasks < kMaxTasks) {
        std::this_thread::yield();
    }
    releasePermits.store(true, std::memory_order_release);
    for (auto& thread : threads) {
        thread.join();
    }

    EXPECT_LE(observedMaximum.load(), kMaxTasks);
    EXPECT_EQ(0U, capacity.Capture().activeTasks);
}

}  // namespace
}  // namespace dcp
