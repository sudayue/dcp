/**
 * @file PlatformCombinedLifecycleTest.cpp
 * @brief combined 组合根生命周期回归
 *
 * 验证架构文档声明的启动顺序合同：控制/执行能力就绪 → 本地节点登记 →
 * ready 发布；以及故障注入下的逆序回滚与资源释放。
 */

#include <atomic>
#include <chrono>
#include <filesystem>
#include <future>
#include <string>
#include <utility>

#include <gtest/gtest.h>

#include "HttpClient.h"
#include "application/PlatformApp.h"
#include "support/PortUtils.h"

namespace dcp {
namespace {

class PlatformCombinedLifecycleTest : public ::testing::Test
{
protected:
    PlatformOptions MakeOptions()
    {
        m_httpPort = dcp::test::AllocateAvailablePort();
        m_rpcPort = dcp::test::AllocateAvailablePort();

        PlatformOptions options;

        options.memoryMaxBytes = 2ULL * 1024 * 1024 * 1024;

        options.managedMemoryBytes = 1024ULL * 1024 * 1024;
        options.httpPort = m_httpPort;
        // 分别分配两端口，不能从 HTTP 端口推导一个未经占用检查的 RPC 端口。
        options.rpcEndpoint = "127.0.0.1:" + std::to_string(m_rpcPort);
        options.projection.dbPath = "/tmp/dcp_combined_lifecycle_" + std::to_string(::getpid()) + ".db";
        options.jobs.resultRetention = std::chrono::seconds(1);
        options.results.directory = options.projection.dbPath.string() + ".results";
        m_resultDirectory = options.results.directory;
        return options;
    }

    bool PortsAllocated() const { return m_httpPort > 0 && m_rpcPort > 0; }

    void TearDown() override { std::filesystem::remove_all(m_resultDirectory); }

private:
    std::filesystem::path m_resultDirectory;
    int m_httpPort = 0;
    int m_rpcPort = 0;
};

TEST_F(PlatformCombinedLifecycleTest, FailAfterMasterStartRollsBackAndFailsIdempotently)
{
    PlatformOptions options = MakeOptions();
    ASSERT_TRUE(PortsAllocated());
    options.failStartStage = [](PlatformStartStage stage) { return stage == PlatformStartStage::kReady; };

    PlatformApp app(options);
    ASSERT_FALSE(app.Start());
    // 回滚后重复 Start 仍稳定失败（注入仍在），不崩溃、不泄漏装配状态
    EXPECT_FALSE(app.Start());
    app.Stop();
}

TEST_F(PlatformCombinedLifecycleTest, SuccessfulStartServesStatusAndStopIsIdempotent)
{
    PlatformOptions options = MakeOptions();
    ASSERT_TRUE(PortsAllocated());

    PlatformApp app(options);
    ASSERT_TRUE(app.Start());

    dcp::test::HttpClient client("127.0.0.1", options.httpPort);
    const auto response = client.Request(brpc::HTTP_METHOD_GET, "/status");
    ASSERT_TRUE(response.response) << response.transportError;
    EXPECT_EQ(200, response.response->statusCode);

    app.Stop();
    app.Stop();  // Stop 幂等
}

TEST_F(PlatformCombinedLifecycleTest, ConcurrentStopAndRestartWaitForTheSameDrain)
{
    using namespace std::chrono_literals;
    auto options = MakeOptions();
    ASSERT_TRUE(PortsAllocated());
    std::promise<void> draining;
    std::promise<void> release;
    auto released = release.get_future().share();
    std::atomic<int> stops{0};
    options.beforeStopDrain = [&] {
        if (stops.fetch_add(1) == 0) {
            draining.set_value();
            released.wait();
        }
    };
    PlatformApp app(options);
    ASSERT_TRUE(app.Start());
    auto first = std::async(std::launch::async, [&] { app.Stop(); });
    const auto entered = draining.get_future().wait_for(3s);
    if (entered != std::future_status::ready) {
        release.set_value();
    }
    ASSERT_EQ(entered, std::future_status::ready);
    std::promise<void> secondEntered;
    auto second = std::async(std::launch::async, [&] {
        secondEntered.set_value();
        app.Stop();
    });
    secondEntered.get_future().wait();
    EXPECT_EQ(second.wait_for(40ms), std::future_status::timeout);
    auto restart = std::async(std::launch::async, [&] { return app.Start(); });
    EXPECT_EQ(restart.wait_for(40ms), std::future_status::timeout);
    release.set_value();
    first.get();
    second.get();
    EXPECT_TRUE(restart.get());
    dcp::test::HttpClient client("127.0.0.1", options.httpPort);
    const auto response = client.Request(brpc::HTTP_METHOD_GET, "/status");
    ASSERT_TRUE(response.response) << response.transportError;
    EXPECT_EQ(response.response->statusCode, 200);
    app.Stop();
}

TEST_F(PlatformCombinedLifecycleTest, FailedStartCanRestartAfterRollback)
{
    auto options = MakeOptions();
    ASSERT_TRUE(PortsAllocated());
    bool first = true;
    options.failStartStage = [&](PlatformStartStage stage) {
        return stage == PlatformStartStage::kReady && std::exchange(first, false);
    };
    PlatformApp app(options);
    EXPECT_FALSE(app.Start());
    EXPECT_TRUE(app.Start());
    app.Stop();
}

}  // namespace
}  // namespace dcp
