/**
 * @file StandaloneAppLifecycleTest.cpp
 * @brief Standalone 组合根生命周期白盒测试
 *
 * 验证架构文档声明的启动顺序合同：Master 控制面先行 → 内嵌 Worker 注册 →
 * ready 发布；以及故障注入下的逆序回滚与资源释放。
 */

#include <atomic>
#include <chrono>
#include <filesystem>
#include <future>
#include <string>
#include <utility>

#include <gtest/gtest.h>
#include <httplib.h>

#include "App/StandaloneApp.h"
#include "PortUtils.h"

namespace dcp {
namespace {

class StandaloneAppLifecycleTest : public ::testing::Test
{
protected:
    StandaloneApp::Options MakeOptions()
    {
        m_httpPort = dcp::test::AllocateAvailablePort();
        m_controlPort = dcp::test::AllocateAvailablePort();
        m_workerPort = dcp::test::AllocateAvailablePort();

        StandaloneApp::Options options;
        options.port = m_httpPort;
        options.workerControlPort = m_controlPort;
        // Worker endpoint 必须是 Master 可反连的固定地址；端口同样经独立分配取得，
        // 不得由 workerControlPort + 1 推导：那个端口未经占用校验，并行测试下会被其他
        // 测试进程持有，导致 Worker 绑定失败
        options.workerEndpoint = "127.0.0.1:" + std::to_string(m_workerPort);
        options.pluginRuntimeDatabasePath = "/tmp/dcp_standalone_lifecycle_" + std::to_string(::getpid()) + ".db";
        options.masterConfig.jobRegistry.resultRetention = std::chrono::seconds(1);
        options.masterConfig.resultStore.directory = options.pluginRuntimeDatabasePath + ".results";
        m_resultDirectory = options.masterConfig.resultStore.directory;
        return options;
    }

    /** @brief 三个监听端口是否均分配成功 */
    bool PortsAllocated() const { return m_httpPort > 0 && m_controlPort > 0 && m_workerPort > 0; }

    void TearDown() override { std::filesystem::remove_all(m_resultDirectory); }

private:
    std::filesystem::path m_resultDirectory;
    int m_httpPort = 0;
    int m_controlPort = 0;
    int m_workerPort = 0;
};

TEST_F(StandaloneAppLifecycleTest, FailAfterMasterStartRollsBackAndFailsIdempotently)
{
    StandaloneApp::Options options = MakeOptions();
    if (!PortsAllocated()) {
        GTEST_SKIP() << "cannot allocate loopback port";
    }
    options.failAfterMasterStart = [] { return true; };

    StandaloneApp app(options);
    ASSERT_FALSE(app.Start());
    // 回滚后重复 Start 仍稳定失败（注入仍在），不崩溃、不泄漏装配状态
    EXPECT_FALSE(app.Start());
    app.Stop();
}

TEST_F(StandaloneAppLifecycleTest, SuccessfulStartServesStatusAndStopIsIdempotent)
{
    StandaloneApp::Options options = MakeOptions();
    if (!PortsAllocated()) {
        GTEST_SKIP() << "cannot allocate loopback port";
    }

    StandaloneApp app(options);
    ASSERT_TRUE(app.Start());

    httplib::Client client("127.0.0.1", options.port);
    const auto response = client.Get("/status");
    ASSERT_TRUE(response);
    EXPECT_EQ(200, response->status);

    app.Stop();
    app.Stop();  // Stop 幂等
}

TEST_F(StandaloneAppLifecycleTest, ConcurrentStopAndRestartWaitForTheSameDrain)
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
    StandaloneApp app(options);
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
    httplib::Client client("127.0.0.1", options.port);
    const auto response = client.Get("/status");
    ASSERT_TRUE(response);
    EXPECT_EQ(response->status, 200);
    app.Stop();
}

TEST_F(StandaloneAppLifecycleTest, FailedStartCanRestartAfterRollback)
{
    auto options = MakeOptions();
    ASSERT_TRUE(PortsAllocated());
    bool first = true;
    options.failAfterMasterStart = [&] { return std::exchange(first, false); };
    StandaloneApp app(options);
    EXPECT_FALSE(app.Start());
    EXPECT_TRUE(app.Start());
    app.Stop();
}

}  // namespace
}  // namespace dcp
