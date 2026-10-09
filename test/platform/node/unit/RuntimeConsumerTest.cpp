/** @brief 只链接 Master runtime 的最小公共头消费者与后台生命周期回归。 */
#include <atomic>
#include <chrono>
#include <stdexcept>
#include <thread>

#include <gtest/gtest.h>

#include "node/NodeService.h"

namespace dcp {
namespace {
TEST(NodeRuntimeConsumer, AutomaticStopAndCallbackExceptionIsolation)
{
    std::atomic<int> callbacks{0};
    NodeServiceOptions options;
    options.heartbeatTimeout = std::chrono::milliseconds(1);
    options.expirySweepInterval = std::chrono::milliseconds(1);
    options.sessionRemovedCallback = [&](const NodeSessionIdentity&) {
        ++callbacks;
        throw std::runtime_error("测试通知失败");
    };
    {
        NodeService service(options);
        ASSERT_TRUE(service.RegisterNode("worker-a", "instance-a", 1).accepted);
        ASSERT_TRUE(service.Start());
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (callbacks.load() == 0 && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        ASSERT_EQ(callbacks.load(), 1);
        EXPECT_EQ(service.NodeCount(), 0U);
        ASSERT_TRUE(service.RegisterNode("worker-b", "instance-b", 1).accepted);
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
