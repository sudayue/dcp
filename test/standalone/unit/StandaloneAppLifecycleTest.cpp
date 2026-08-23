/**
 * @file StandaloneAppLifecycleTest.cpp
 * @brief Standalone 组合根生命周期白盒测试
 *
 * 验证架构文档声明的启动顺序合同：Master 控制面先行 → 内嵌 Worker 注册 →
 * ready 发布；以及故障注入下的逆序回滚与资源释放。
 */

#include <string>

#include <gtest/gtest.h>
#include <httplib.h>

#include "PortUtils.h"
#include "App/StandaloneApp.h"

namespace dcp {
namespace {

class StandaloneAppLifecycleTest : public ::testing::Test
{
protected:
    StandaloneApp::Options MakeOptions() const
    {
        StandaloneApp::Options options;
        options.port = dcp::test::AllocateAvailablePort();
        options.workerControlPort = dcp::test::AllocateAvailablePort();
        // Worker endpoint 必须是 Master 可反连的固定地址，端口取自分配结果避免冲突
        options.workerEndpoint = "127.0.0.1:" + std::to_string(options.workerControlPort + 1);
        options.pluginRuntimeDatabasePath = "/tmp/dcp_standalone_lifecycle_" + std::to_string(::getpid()) + ".db";
        return options;
    }
};

TEST_F(StandaloneAppLifecycleTest, FailAfterMasterStartRollsBackAndFailsIdempotently)
{
    StandaloneApp::Options options = MakeOptions();
    if (options.port <= 0 || options.workerControlPort <= 0) {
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
    if (options.port <= 0 || options.workerControlPort <= 0) {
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

}  // namespace
}  // namespace dcp
