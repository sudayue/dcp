/**
 * @file PlatformCombinedLifecycleTest.cpp
 * @brief combined 组合根生命周期回归
 *
 * 验证架构文档声明的启动顺序合同：控制/执行能力就绪 → 本地节点登记 →
 * ready 发布；以及故障注入下的逆序回滚与资源释放。
 */

#include <atomic>
#include <chrono>
#include <exception>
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

        options.httpPort = m_httpPort;
        // 分别分配两端口，不能从 HTTP 端口推导一个未经占用检查的 RPC 端口。
        options.rpcEndpoint = "127.0.0.1:" + std::to_string(m_rpcPort);
        options.projection.dbPath = "/tmp/dcp_combined_lifecycle_" + std::to_string(::getpid()) + ".db";
        options.payloadDirectory = options.projection.dbPath.string() + ".cache";
        options.resultCacheDirectory = options.payloadDirectory / "result-cache";
        m_payloadDirectory = options.payloadDirectory;
        return options;
    }

    bool PortsAllocated() const { return m_httpPort > 0 && m_rpcPort > 0; }

    void TearDown() override { std::filesystem::remove_all(m_payloadDirectory); }

private:
    std::filesystem::path m_payloadDirectory;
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
    const auto response = client.Request(brpc::HTTP_METHOD_GET, "/api/dcp/v4/status");
    if (!response.response) {
        FAIL() << "启动后的状态查询未收到HTTP响应：" << response.transportError;
    }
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
    const auto response = client.Request(brpc::HTTP_METHOD_GET, "/api/dcp/v4/status");
    if (!response.response) {
        FAIL() << "并发停止重启后的状态查询未收到HTTP响应：" << response.transportError;
    }
    EXPECT_EQ(response.response->statusCode, 200);
    app.Stop();
}

TEST_F(PlatformCombinedLifecycleTest, FailedStartReleasesLifecycleBeforeReadingDiagnostic)
{
    using namespace std::chrono_literals;
    auto options = MakeOptions();
    ASSERT_TRUE(PortsAllocated());
    std::promise<void> readingDiagnostic;
    std::promise<void> releaseDiagnostic;
    auto released = releaseDiagnostic.get_future().share();
    class StartupFailure final : public std::exception
    {
    public:
        StartupFailure(std::promise<void>& reading, std::shared_future<void> released)
            : m_reading(reading)
            , m_released(std::move(released))
        {
        }

        const char* what() const noexcept override
        {
            m_reading.set_value();
            m_released.wait();
            return "启动诊断尚未交付";
        }

    private:
        std::promise<void>& m_reading;
        std::shared_future<void> m_released;
    };
    bool fail = true;
    options.failStartStage = [&](PlatformStartStage stage) {
        if (stage == PlatformStartStage::kReady && std::exchange(fail, false)) {
            throw StartupFailure(readingDiagnostic, released);
        }
        return false;
    };
    PlatformApp app(options);
    std::string error;
    auto starting = std::async(std::launch::async, [&] { return app.Start(error); });
    EXPECT_EQ(readingDiagnostic.get_future().wait_for(3s), std::future_status::ready);
    auto stopping = std::async(std::launch::async, [&] { return app.Stop(); });
    // 诊断阻塞时启动尝试已经发布，Stop 可以独立返回。
    EXPECT_EQ(stopping.wait_for(1s), std::future_status::ready);
    releaseDiagnostic.set_value();
    EXPECT_TRUE(stopping.get());
    EXPECT_FALSE(starting.get());
    EXPECT_EQ(error, "启动诊断尚未交付");
    EXPECT_TRUE(app.Start(error)) << error;
    EXPECT_TRUE(app.Stop());
}
}  // namespace
}  // namespace dcp
