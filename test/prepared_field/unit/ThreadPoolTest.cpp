#include <atomic>
#include <chrono>
#include <future>
#include <memory>
#include <mutex>
#include <set>
#include <stdexcept>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "ThreadPool.h"

namespace {
using Clock = std::chrono::steady_clock;

TEST(PreparedFieldThreadPool, RejectsInvalidSizeAndRollsBackPartialConstruction)
{
    EXPECT_THROW(ThreadPool(0), std::invalid_argument);
    EXPECT_THROW(ThreadPool(9), std::invalid_argument);
    std::atomic<bool> workerExited{false};
    int launched = 0;
    EXPECT_THROW(
        ThreadPool(
            2,
            [&](std::function<void()> work) {
                if (++launched == 2) {
                    throw std::runtime_error("模拟线程创建失败");
                }
                return std::thread([&, work = std::move(work)] {
                    work();
                    workerExited.store(true);
                });
            }
        ),
        std::runtime_error
    );
    EXPECT_TRUE(workerExited.load());
}

TEST(PreparedFieldThreadPool, ReusesWorkersAndPropagatesExceptions)
{
    ThreadPool pool(2);
    std::mutex mutex;
    std::set<std::thread::id> identities;
    for (int request = 0; request < 20; ++request) {
        ThreadPool::TaskGroup group;
        auto result = pool.Enqueue(group, [&] {
            std::lock_guard<std::mutex> lock(mutex);
            identities.insert(std::this_thread::get_id());
        });
        result.get();
        group.Wait();
    }
    EXPECT_LE(identities.size(), 2U);
    ThreadPool::TaskGroup group;
    auto failure = pool.Enqueue(group, [] { throw std::runtime_error("模拟求解异常"); });
    EXPECT_THROW(failure.get(), std::runtime_error);
    EXPECT_TRUE(group.WaitUntil(Clock::now() + std::chrono::seconds(1)));
    EXPECT_EQ(pool.enqueue([] { return 42; }).get(), 42);
}

struct CaptureGate
{
    std::promise<void>& destructorStarted;
    std::shared_future<void> release;
    std::atomic<bool>& retired;

    CaptureGate(std::promise<void>& started, std::shared_future<void> gate, std::atomic<bool>& released)
        : destructorStarted(started)
        , release(std::move(gate))
        , retired(released)
    {
    }

    ~CaptureGate()
    {
        destructorStarted.set_value();
        release.wait();
        retired.store(true);
    }
};

TEST(PreparedFieldThreadPool, CompletionCoversCallableCaptureDestruction)
{
    ThreadPool pool(1);
    ThreadPool::TaskGroup group;
    std::promise<void> begin;
    std::promise<void> release;
    std::promise<void> destructorStarted;
    std::atomic<bool> retired{false};
    auto started = destructorStarted.get_future();
    auto capture = std::make_shared<CaptureGate>(destructorStarted, release.get_future().share(), retired);
    auto result = pool.Enqueue(group, [capture, gate = begin.get_future().share()] { gate.wait(); });
    capture.reset();
    begin.set_value();
    ASSERT_EQ(started.wait_for(std::chrono::seconds(1)), std::future_status::ready);
    EXPECT_FALSE(group.WaitUntil(Clock::now() + std::chrono::milliseconds(10)));
    EXPECT_FALSE(pool.DrainUntil(Clock::now() + std::chrono::milliseconds(10)));
    EXPECT_EQ(result.wait_for(std::chrono::milliseconds(0)), std::future_status::timeout);
    release.set_value();
    result.get();
    group.Wait();
    EXPECT_TRUE(retired.load());
}

TEST(PreparedFieldThreadPool, PartialSubmissionAndDeadlineKeepAcceptedTasksAlive)
{
    ThreadPool pool(1);
    ThreadPool::TaskGroup group;
    std::promise<void> release;
    auto result = pool.Enqueue(group, [gate = release.get_future().share()] { gate.wait(); });
    pool.Close();
    EXPECT_THROW(pool.Enqueue(group, [] {}), std::runtime_error);
    EXPECT_FALSE(pool.CloseAndDrainUntil(Clock::now() + std::chrono::milliseconds(10)));
    release.set_value();
    result.get();
    EXPECT_TRUE(group.WaitUntil(Clock::now() + std::chrono::seconds(1)));
    EXPECT_TRUE(pool.CloseAndDrainUntil(Clock::now() + std::chrono::seconds(1)));
    EXPECT_TRUE(pool.CloseAndDrainUntil(Clock::now() + std::chrono::seconds(1)));
}
}  // namespace
