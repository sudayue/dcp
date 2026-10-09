/**
 * @file HttpServerTest.cpp
 * @brief Master 北向 HttpServer（cpp-httplib 封装）生命周期与 /status 探针单元测试
 */

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>
#include <httplib.h>

#include "api/HttpServer.h"
#include "support/PortUtils.h"

namespace {

/** @brief 停机排空用例的单请求时延；置于文件级匿名命名空间供 lambda 直接使用 */
constexpr auto kHandlerDelay = std::chrono::milliseconds(100);

/** @brief 构造只改指定字段的 HttpServerOptions，其余取默认 */
dcp::HttpServerOptions MakeOptions(int workerThreads)
{
    dcp::HttpServerOptions options;
    options.workerThreads = workerThreads;
    return options;
}

}  // namespace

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

TEST(HttpServerTest, BindsConfiguredListenAddress)
{
    const int port = dcp::test::AllocateAvailablePort();
    if (port <= 0) {
        GTEST_SKIP() << "cannot allocate loopback port";
    }

    // 监听地址可配置：显式绑定回环地址后 Start 成功且回环客户端可达
    auto options = MakeOptions(2);
    options.listenAddress = "127.0.0.1";
    dcp::HttpServer server(options);
    ASSERT_TRUE(server.Start(port));

    httplib::Client client("127.0.0.1", port);
    const auto response = client.Get("/status");
    ASSERT_TRUE(response);
    EXPECT_EQ(200, response->status);

    server.Stop();
    server.Join();
}

TEST(HttpServerTest, StartFailsWhenListenAddressNotLocal)
{
    // 192.0.2.0/24 为 RFC 5737 文档用地址，本机不持有；绑定必须失败而不是静默回退到 0.0.0.0
    auto options = MakeOptions(2);
    options.listenAddress = "192.0.2.1";
    dcp::HttpServer server(options);
    EXPECT_FALSE(server.Start(1));

    server.Stop();
    server.Join();
}

TEST(HttpServerTest, ZeroLimitsAreRejectedAtConstruction)
{
    // 0 在 cpp-httplib 中意味着“不限制”，会使待处理队列与停机排空无界，不得静默接受
    auto zeroQueued = MakeOptions(2);
    zeroQueued.maxQueuedRequests = 0;
    EXPECT_THROW(dcp::HttpServer server(zeroQueued), std::invalid_argument);

    auto zeroPayload = MakeOptions(2);
    zeroPayload.payloadMaxLength = 0;
    EXPECT_THROW(dcp::HttpServer server(zeroPayload), std::invalid_argument);

    auto emptyAddress = MakeOptions(2);
    emptyAddress.listenAddress = "";
    EXPECT_THROW(dcp::HttpServer server(emptyAddress), std::invalid_argument);

    EXPECT_THROW(dcp::HttpServer server(0), std::invalid_argument);
}

TEST(HttpServerTest, RejectsOversizedPayload)
{
    const int port = dcp::test::AllocateAvailablePort();
    if (port <= 0) {
        GTEST_SKIP() << "cannot allocate loopback port";
    }

    auto options = MakeOptions(2);
    options.payloadMaxLength = 64;
    dcp::HttpServer server(options);
    std::atomic<int> served{0};
    server.HandleAllMethods(R"(/api/dcp/v1/.*)", [&served](const httplib::Request&, httplib::Response& response) {
        served.fetch_add(1, std::memory_order_relaxed);
        response.status = 200;
        response.set_content("ok", "text/plain");
    });
    ASSERT_TRUE(server.Start(port));

    httplib::Client client("127.0.0.1", port);
    // 超限载荷在读取阶段即被拒，handler 不得被调用（不付出 DOM 解析成本）
    const auto oversized = client.Post("/api/dcp/v1/large", std::string(4096, 'x'), "application/json");
    ASSERT_TRUE(oversized);
    EXPECT_EQ(413, oversized->status);

    // 未超限仍正常服务
    const auto small = client.Post("/api/dcp/v1/small", std::string(16, 'y'), "application/json");
    ASSERT_TRUE(small);
    EXPECT_EQ(200, small->status);
    EXPECT_EQ(1, served.load(std::memory_order_relaxed));

    server.Stop();
    server.Join();
}

TEST(HttpServerTest, BoundQueuedRequestsShedsLoad)
{
    const int port = dcp::test::AllocateAvailablePort();
    if (port <= 0) {
        GTEST_SKIP() << "cannot allocate loopback port";
    }

    // 1 工作线程 + 队列上限 1：首个请求占住线程并阻塞在 latch 上，
    // 后两个并发请求中只能有一个入队，另一个必须被丢弃
    auto options = MakeOptions(1);
    options.maxQueuedRequests = 1;
    dcp::HttpServer server(options);

    std::atomic<int> entered{0};
    std::atomic<int> served{0};
    std::atomic<int> finished{0};
    std::mutex latchMutex;
    std::condition_variable latchCondition;
    bool releaseLatch = false;
    server.HandleAllMethods(R"(/api/dcp/v1/.*)", [&](const httplib::Request&, httplib::Response& response) {
        // 进入 handler 即证明该请求已被工作线程取出，队列已腾出空位
        entered.fetch_add(1, std::memory_order_release);
        std::unique_lock<std::mutex> lock(latchMutex);
        latchCondition.wait(lock, [&releaseLatch]() { return releaseLatch; });
        served.fetch_add(1, std::memory_order_relaxed);
        response.status = 200;
        response.set_content("ok", "text/plain");
    });
    ASSERT_TRUE(server.Start(port));

    std::atomic<int> succeeded{0};
    const auto sendRequest = [port, &succeeded, &finished]() {
        httplib::Client client("127.0.0.1", port);
        client.set_connection_timeout(5, 0);
        client.set_read_timeout(5, 0);
        const auto response = client.Get("/api/dcp/v1/bounded");
        if (response && response->status == 200) {
            succeeded.fetch_add(1, std::memory_order_relaxed);
        }
        finished.fetch_add(1, std::memory_order_relaxed);
    };

    // 先让首个请求确实进入 handler（而不是仅已入队），否则队列仍非空，
    // 后两个请求会被全部丢弃，断言无法确定
    std::thread firstClient(sendRequest);
    for (int attempt = 0; attempt < 5000 && entered.load(std::memory_order_acquire) == 0; ++attempt) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    ASSERT_EQ(1, entered.load(std::memory_order_acquire));

    std::thread secondClient(sendRequest);
    std::thread thirdClient(sendRequest);
    // 被丢弃的那个因服务端立即关闭连接而很快结束；排队中的那个仍阻塞。
    // 因此 finished 首次变为 1 即证明丢弃已发生，无需固定 sleep
    for (int attempt = 0; attempt < 5000 && finished.load(std::memory_order_acquire) == 0; ++attempt) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    EXPECT_EQ(1, finished.load(std::memory_order_acquire));
    EXPECT_EQ(1, entered.load(std::memory_order_acquire));

    {
        std::lock_guard<std::mutex> lock(latchMutex);
        releaseLatch = true;
    }
    latchCondition.notify_all();
    firstClient.join();
    secondClient.join();
    thirdClient.join();

    // 在途 1 + 排队 1 = 2；第三个被丢弃，而不是无限期排队
    EXPECT_EQ(2, succeeded.load(std::memory_order_relaxed));
    EXPECT_EQ(2, served.load(std::memory_order_relaxed));
    EXPECT_EQ(2, entered.load(std::memory_order_acquire));

    server.Stop();
    server.Join();
}

TEST(HttpServerTest, JoinIsBoundedByQueueLimit)
{
    const int port = dcp::test::AllocateAvailablePort();
    if (port <= 0) {
        GTEST_SKIP() << "cannot allocate loopback port";
    }

    // 停机排空上界 ≈ (在途 + 排队) / 线程数 × 单请求时延；队列上限使该上界可计算。
    // 1 线程、队列上限 1、单请求 100ms：无论发多少请求，排空最多 2 份
    auto options = MakeOptions(1);
    options.maxQueuedRequests = 1;
    dcp::HttpServer server(options);
    server.HandleAllMethods(R"(/api/dcp/v1/.*)", [](const httplib::Request&, httplib::Response& response) {
        std::this_thread::sleep_for(kHandlerDelay);
        response.status = 200;
        response.set_content("ok", "text/plain");
    });
    ASSERT_TRUE(server.Start(port));

    std::vector<std::thread> clients;
    for (int requestIndex = 0; requestIndex < 8; ++requestIndex) {
        clients.emplace_back([port]() {
            httplib::Client client("127.0.0.1", port);
            client.set_connection_timeout(5, 0);
            client.set_read_timeout(10, 0);
            (void)client.Get("/api/dcp/v1/slow");
        });
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(200));

    server.Stop();
    const auto joinStarted = std::chrono::steady_clock::now();
    server.Join();
    const auto joinElapsed = std::chrono::steady_clock::now() - joinStarted;
    for (auto& client : clients) {
        client.join();
    }

    // 上界：已在途/已排队的最多 2 份 × 100ms，再给调度与关闭开销留充裕余量。
    // 若队列无界，8 份慢请求会使其接近 800ms 以上
    EXPECT_LT(joinElapsed, std::chrono::milliseconds(600));
}

TEST(HttpServerTest, ReadyFollowsFormalComponentState)
{
    const int port = dcp::test::AllocateAvailablePort();
    ASSERT_GT(port, 0);
    dcp::HttpServer server(2);
    server.SetReady(false);
    ASSERT_TRUE(server.Start(port));
    httplib::Client client("127.0.0.1", port);
    auto response = client.Get("/status");
    ASSERT_TRUE(response);
    EXPECT_EQ(response->status, 503);
    server.SetReady(true);
    response = client.Get("/status");
    ASSERT_TRUE(response);
    EXPECT_EQ(response->status, 200);
    server.SetReady(false);
    response = client.Get("/status");
    ASSERT_TRUE(response);
    EXPECT_EQ(response->status, 503);
}

TEST(HttpServerTest, DelayedListenerAndThreadFailureReleaseBinding)
{
    for (const int mode : {1, 2}) {
        const int port = dcp::test::AllocateAvailablePort();
        ASSERT_GT(port, 0);
        auto options = MakeOptions(2);
        options.listenReadyTimeout = std::chrono::milliseconds(10);
        dcp::HttpServer server(options, [mode](std::function<void()> routine) {
            if (mode == 2) {
                throw std::runtime_error("测试线程创建失败");
            }
            return std::thread([routine = std::move(routine)] {
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
                routine();
            });
        });
        const auto started = std::chrono::steady_clock::now();
        EXPECT_FALSE(server.Start(port));
        EXPECT_LT(std::chrono::steady_clock::now() - started, std::chrono::seconds(1));
        server.Stop();
        server.Join();
        dcp::HttpServer replacement(2);
        EXPECT_TRUE(replacement.Start(port));
    }
}

TEST(HttpServerTest, SharedBodyBudgetRejectsConcurrentInputAndReturnsAfterHandlerTail)
{
    const int port = dcp::test::AllocateAvailablePort();
    ASSERT_GT(port, 0);
    auto options = MakeOptions(3);
    options.payloadMaxLength = 64;
    options.maxBufferedPayloadBytes = 64;
    dcp::HttpServer server(options);
    std::promise<void> entered;
    std::promise<void> released;
    auto release = released.get_future().share();
    std::atomic<int> calls{0};
    server.HandlePost(
        "/body",
        [&](const httplib::Request&, httplib::Response& response, const dcp::HttpServer::BodyReader& reader) {
            auto body = reader();
            if (!body) {
                return;
            }
            if (++calls == 1) {
                entered.set_value();
                release.wait();
            }
            response.set_content(*body, "text/plain");
        }
    );
    ASSERT_TRUE(server.Start(port));
    auto first = std::async(std::launch::async, [port] {
        httplib::Client client("127.0.0.1", port);
        return client.Post("/body", std::string(64, 'a'), "text/plain");
    });
    EXPECT_EQ(entered.get_future().wait_for(std::chrono::seconds(2)), std::future_status::ready);
    httplib::Client client("127.0.0.1", port);
    auto second = client.Post("/body", std::string(64, 'b'), "text/plain");
    EXPECT_TRUE(second);
    if (second) {
        EXPECT_EQ(second->status, 503);
    }
    auto metadata = client.Get("/status");
    EXPECT_TRUE(metadata);
    if (metadata) {
        EXPECT_EQ(metadata->status, 200);
    }
    released.set_value();
    const auto completed = first.get();
    ASSERT_TRUE(completed);
    EXPECT_EQ(completed->status, 200);
    second = client.Post("/body", std::string(64, 'b'), "text/plain");
    ASSERT_TRUE(second);
    EXPECT_EQ(second->status, 200);
    EXPECT_EQ(calls.load(), 2);
}
