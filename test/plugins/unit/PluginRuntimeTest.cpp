/**
 * @file PluginRuntimeTest.cpp
 * @brief Plugin 同步运行时测试
 */

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>

#include <gtest/gtest.h>

#include "plugins/Core/PluginRuntime.h"

namespace dcp::plugin {
namespace {

class FakeExecutor final : public PluginExecutor
{
public:
    FakeExecutor()
    {
        m_descriptor.identity.key = {PluginType::kModel, "acoustic", 12};
        m_descriptor.identity.name = "Bellhop 声场模型";
    }

    const PluginDescriptor& Descriptor() const noexcept override { return m_descriptor; }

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
        return {true, m_invalidResult ? "[]" : R"({"echo":)" + std::string(payloadJson) + "}", {}};
    }

    bool Healthy(std::string&) const override { return true; }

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
    bool m_invalidResult = false;
    std::atomic<int> m_calls{0};

private:
    PluginDescriptor m_descriptor;
    std::mutex m_mutex;
    std::condition_variable m_condition;
    bool m_blocked = false;
    bool m_entered = false;
};

PluginRuntimeOptions MakeOptions(std::size_t maxRunning = 1, std::size_t maxQueued = 1)
{
    PluginRuntimeOptions options;
    options.instanceId = "plugin-instance";
    options.maxRunning = maxRunning;
    options.maxQueued = maxQueued;
    options.maxPayloadBytes = 64;
    options.maxResultBytes = 128;
    return options;
}

TEST(PluginRuntimeTest, ExecutesValidJsonObject)
{
    auto executor = std::make_unique<FakeExecutor>();
    auto* observer = executor.get();
    PluginRuntime runtime(std::move(executor), MakeOptions());

    const auto result = runtime.Calculate(R"({"input":1})");
    EXPECT_EQ(PluginCalculateStatus::kSuccess, result.status);
    EXPECT_EQ(R"({"echo":{"input":1}})", result.data);
    EXPECT_EQ(1, observer->m_calls.load());
    EXPECT_EQ("plugin-instance", runtime.InstanceId());
    EXPECT_EQ(12, runtime.Descriptor().identity.key.id);
}

TEST(PluginRuntimeTest, RejectsInvalidOrOversizedInput)
{
    PluginRuntime runtime(std::make_unique<FakeExecutor>(), MakeOptions());
    EXPECT_EQ(PluginCalculateStatus::kInvalidArgument, runtime.Calculate("[]").status);
    EXPECT_EQ(PluginCalculateStatus::kInvalidArgument, runtime.Calculate("invalid").status);
    EXPECT_EQ(PluginCalculateStatus::kInvalidArgument, runtime.Calculate(std::string(65, 'x')).status);
}

TEST(PluginRuntimeTest, MapsExecutorFailureExceptionAndInvalidResult)
{
    auto executor = std::make_unique<FakeExecutor>();
    auto* observer = executor.get();
    PluginRuntime runtime(std::move(executor), MakeOptions());
    observer->m_fail = true;
    EXPECT_EQ(PluginCalculateStatus::kFailed, runtime.Calculate("{}").status);
    observer->m_fail = false;
    observer->m_throw = true;
    EXPECT_EQ(PluginCalculateStatus::kFailed, runtime.Calculate("{}").status);
    observer->m_throw = false;
    observer->m_invalidResult = true;
    EXPECT_EQ(PluginCalculateStatus::kFailed, runtime.Calculate("{}").status);
}

TEST(PluginRuntimeTest, CapacityRejectsWhenNoQueueSlotRemains)
{
    auto executor = std::make_unique<FakeExecutor>();
    auto* observer = executor.get();
    observer->Block();
    PluginRuntime runtime(std::move(executor), MakeOptions(1, 0));
    PluginCalculateResult first;
    std::thread caller([&]() { first = runtime.Calculate("{}"); });
    ASSERT_TRUE(observer->WaitEntered());

    EXPECT_EQ(PluginCalculateStatus::kUnavailable, runtime.Calculate("{}").status);
    observer->Release();
    caller.join();
    EXPECT_EQ(PluginCalculateStatus::kSuccess, first.status);
}

TEST(PluginRuntimeTest, StopWaitsForActiveExecutionAndRejectsNewWork)
{
    auto executor = std::make_unique<FakeExecutor>();
    auto* observer = executor.get();
    observer->Block();
    PluginRuntime runtime(std::move(executor), MakeOptions());
    std::thread caller([&]() { runtime.Calculate("{}"); });
    ASSERT_TRUE(observer->WaitEntered());
    std::atomic<bool> stopped{false};
    std::thread stopper([&]() {
        runtime.Stop();
        stopped.store(true, std::memory_order_release);
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    EXPECT_FALSE(stopped.load(std::memory_order_acquire));
    EXPECT_EQ(PluginCalculateStatus::kUnavailable, runtime.Calculate("{}").status);
    observer->Release();
    caller.join();
    stopper.join();
    EXPECT_TRUE(stopped.load(std::memory_order_acquire));
}

}  // namespace
}  // namespace dcp::plugin
