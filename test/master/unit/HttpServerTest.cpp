/**
 * @file HttpServerTest.cpp
 * @brief Master 北向 HttpServer（cpp-httplib 封装）生命周期与 /status 探针单元测试
 */

#include <atomic>
#include <chrono>
#include <memory>
#include <string>
#include <thread>
#include <vector>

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

    dcp::HttpServer server(4);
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

    dcp::HttpServer server(4);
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

    dcp::HttpServer server(4);
    ASSERT_TRUE(server.Start(port));
    EXPECT_FALSE(server.Start(port));

    server.Stop();
    server.Join();
}

TEST(HttpServerTest, StopAndJoinWithoutStartAreSafe)
{
    dcp::HttpServer server(4);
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

    dcp::HttpServer blocker(4);
    ASSERT_TRUE(blocker.Start(port));

    dcp::HttpServer server(4);
    EXPECT_FALSE(server.Start(port));

    blocker.Stop();
    blocker.Join();
}

TEST(HttpServerTest, ConfiguredThreadPoolServesConcurrentRequests)
{
    const int port = dcp::test::AllocateAvailablePort();
    if (port <= 0) {
        GTEST_SKIP() << "cannot allocate loopback port";
    }

    // 4 线程池服务 8 个并发慢请求：排队后必须全部完成，验证显式线程池配置生效
    dcp::HttpServer server(4);
    std::atomic<int> served{0};
    server.HandleAllMethods(R"(/api/dcp/v1/.*)", [&served](const httplib::Request&, httplib::Response& response) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        served.fetch_add(1, std::memory_order_relaxed);
        response.status = 200;
        response.set_content("ok", "text/plain");
    });
    ASSERT_TRUE(server.Start(port));

    std::vector<std::thread> clients;
    for (int requestIndex = 0; requestIndex < 8; ++requestIndex) {
        clients.emplace_back([port]() {
            httplib::Client client("127.0.0.1", port);
            const auto response = client.Get("/api/dcp/v1/concurrent");
            EXPECT_TRUE(response);
            if (response) {
                EXPECT_EQ(200, response->status);
            }
        });
    }
    for (auto& client : clients) {
        client.join();
    }
    EXPECT_EQ(8, served.load(std::memory_order_relaxed));

    server.Stop();
    server.Join();
}
