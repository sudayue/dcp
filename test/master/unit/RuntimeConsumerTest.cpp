/** @brief 只链接 Master runtime 的最小公共头消费者与后台生命周期回归。 */
#include <atomic>
#include <chrono>
#include <stdexcept>
#include <thread>

#include <gtest/gtest.h>

#include "runtime/job/JobRegistry.h"
#include "runtime/node/WorkerService.h"
#include "runtime/projection/RuntimeDb.h"

namespace dcp {
namespace {
TEST(MasterRuntimeConsumer, AutomaticStopAndCallbackExceptionIsolation)
{
    RuntimeDb database({":memory:", "master"});
    std::atomic<int> callbacks{0};
    WorkerServiceOptions options;
    options.heartbeatTimeout = std::chrono::milliseconds(1);
    options.expirySweepInterval = std::chrono::milliseconds(1);
    options.sessionRemovedCallback = [&](const WorkerSession&) {
        ++callbacks;
        throw std::runtime_error("测试通知失败");
    };
    {
        WorkerService service(options, database);
        ASSERT_TRUE(service.RegisterWorker("worker-a", "instance-a", 1).accepted);
        ASSERT_TRUE(service.Start());
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (callbacks.load() == 0 && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        ASSERT_EQ(callbacks.load(), 1);
        EXPECT_EQ(service.WorkerCount(), 0U);
        ASSERT_TRUE(service.RegisterWorker("worker-b", "instance-b", 1).accepted);
        while (callbacks.load() == 1 && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        EXPECT_EQ(callbacks.load(), 2);
    }
    // 不显式调用 Stop；析构必须等待后台扫描结束。
    const auto completed = callbacks.load();
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    EXPECT_EQ(callbacks.load(), completed);
}
}  // namespace
}  // namespace dcp
