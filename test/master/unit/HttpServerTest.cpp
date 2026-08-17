/**
 * @file HttpServerTest.cpp
 * @brief Master 北向 HttpServer（cpp-httplib 封装）生命周期与 /status 探针单元测试
 */

#include <memory>
#include <string>

#include <gtest/gtest.h>
#include <httplib.h>

#include "Http/HttpServer.h"
#include "PortUtils.h"

TEST(HttpServerTest, StartServesStatusProbeAndStopJoin)
{
    const int port = dcp::test::AllocateAvailablePort();
    if (port <= 0) {
        GTEST_SKIP() << "cannot allocate loopback port";
    }

    dcp::HttpServer server;
    ASSERT_TRUE(server.Start(port));

    httplib::Client client("127.0.0.1", port);
    const auto response = client.Get("/status");
    ASSERT_TRUE(response);
    EXPECT_EQ(200, response->status);

    server.Stop();
    server.Join();
}

TEST(HttpServerTest, RestartAfterStopIsRejected)
{
    const int port = dcp::test::AllocateAvailablePort();
    if (port <= 0) {
        GTEST_SKIP() << "cannot allocate loopback port";
    }

    dcp::HttpServer server;
    ASSERT_TRUE(server.Start(port));
    server.Stop();
    server.Join();

    // Start-Stop-Start 语义明确禁止：同一实例 Stop 后不可再次启动
    EXPECT_FALSE(server.Start(port));
}

TEST(HttpServerTest, DuplicateStartIsRejected)
{
    const int port = dcp::test::AllocateAvailablePort();
    if (port <= 0) {
        GTEST_SKIP() << "cannot allocate loopback port";
    }

    dcp::HttpServer server;
    ASSERT_TRUE(server.Start(port));
    EXPECT_FALSE(server.Start(port));

    server.Stop();
    server.Join();
}

TEST(HttpServerTest, StopAndJoinWithoutStartAreSafe)
{
    dcp::HttpServer server;
    server.Stop();
    server.Join();
    server.Stop();
    server.Join();
}

TEST(HttpServerTest, StartFailsWhenPortOccupied)
{
    const int port = dcp::test::AllocateAvailablePort();
    if (port <= 0) {
        GTEST_SKIP() << "cannot allocate loopback port";
    }

    dcp::HttpServer blocker;
    ASSERT_TRUE(blocker.Start(port));

    dcp::HttpServer server;
    EXPECT_FALSE(server.Start(port));

    blocker.Stop();
    blocker.Join();
}
