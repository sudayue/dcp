/** @brief 有限 HTTP 发送窗口、冷热结果和断连后的真实资源尾部回归。 */

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include <arpa/inet.h>
#include <brpc/channel.h>
#include <brpc/controller.h>
#include <gflags/gflags.h>
#include <gtest/gtest.h>
#include <sys/socket.h>
#include <unistd.h>

#include "api/HttpServer.h"
#include "infra/file/UniqueFileDescriptor.h"
#include "infra/storage/FileStore.h"
#include "job/JobResult.h"
#include "support/HttpClient.h"
#include "support/PortUtils.h"
#include "support/TestHelpers.h"

namespace brpc {
DECLARE_int64(socket_max_unwritten_bytes);
DECLARE_int32(socket_send_buffer_size);
}  // namespace brpc

namespace {
using namespace std::chrono_literals;
constexpr std::size_t kMiB = 1024 * 1024;
constexpr std::string_view kCalculatePath = "/api/dcp/v4/plugins/test.output/calculate";

/** @brief 只改变本测试进程的 socket 策略，制造有界且可观测的发送背压。 */
class SocketBackpressure final
{
public:
    SocketBackpressure()
        : m_unwritten(brpc::FLAGS_socket_max_unwritten_bytes)
        , m_sendBuffer(brpc::FLAGS_socket_send_buffer_size)
    {
        brpc::FLAGS_socket_max_unwritten_bytes = 32 * 1024;
        brpc::FLAGS_socket_send_buffer_size = 4096;
    }
    ~SocketBackpressure()
    {
        brpc::FLAGS_socket_max_unwritten_bytes = m_unwritten;
        brpc::FLAGS_socket_send_buffer_size = m_sendBuffer;
    }
    SocketBackpressure(const SocketBackpressure&) = delete;
    SocketBackpressure& operator=(const SocketBackpressure&) = delete;

private:
    std::int64_t m_unwritten;
    int m_sendBuffer;
};

/** @brief 客户端在读头后可以保持不消费正文；关闭由服务端或测试明确触发。 */
class SlowConnection final
{
public:
    explicit SlowConnection(int port)
        : m_socket(socket(AF_INET, SOCK_STREAM, 0))
    {
        if (m_socket.Get() < 0) {
            throw std::runtime_error("发送测试 socket 创建失败");
        }
        const int receiveBuffer = 4096;
        const timeval timeout{5, 0};
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_port = htons(static_cast<std::uint16_t>(port));
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (setsockopt(m_socket.Get(), SOL_SOCKET, SO_RCVBUF, &receiveBuffer, sizeof(receiveBuffer)) != 0 ||
            setsockopt(m_socket.Get(), SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) != 0 ||
            setsockopt(m_socket.Get(), SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout)) != 0 ||
            connect(m_socket.Get(), reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0) {
            throw std::runtime_error("发送测试 socket 配置或连接失败");
        }
    }
    ~SlowConnection() { Abort(); }
    SlowConnection(const SlowConnection&) = delete;
    SlowConnection& operator=(const SlowConnection&) = delete;

    void Submit()
    {
        std::string_view remaining =
            "POST /api/dcp/v4/plugins/test.output/calculate HTTP/1.1\r\nHost: localhost\r\n"
            "Content-Type: application/json\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
        while (!remaining.empty()) {
            const auto count = send(m_socket.Get(), remaining.data(), remaining.size(), MSG_NOSIGNAL);
            if (count < 0 && errno == EINTR) {
                continue;
            }
            if (count <= 0) {
                throw std::runtime_error("发送测试请求写入失败");
            }
            remaining.remove_prefix(static_cast<std::size_t>(count));
        }
    }
    std::string ReadHeaders()
    {
        while (m_wire.find("\r\n\r\n") == std::string::npos) {
            if (!ReadPart()) {
                throw std::runtime_error("发送测试未收到完整响应头");
            }
            if (m_wire.size() > 64 * 1024) {
                throw std::runtime_error("发送测试响应头超过限额");
            }
        }
        auto headers = m_wire.substr(0, m_wire.find("\r\n\r\n") + 4);
        std::ranges::transform(headers, headers.begin(), [](unsigned char value) {
            return static_cast<char>(std::tolower(value));
        });
        return headers;
    }
    std::string ReadUntilClosed()
    {
        // 开始消费时放开客户端缓存；此前的慢读门闩不依赖 sleep 或服务端实现细节。
        const int receiveBuffer = 4 * static_cast<int>(kMiB);
        if (setsockopt(m_socket.Get(), SOL_SOCKET, SO_RCVBUF, &receiveBuffer, sizeof(receiveBuffer)) != 0) {
            throw std::runtime_error("发送测试客户端接收缓存更新失败");
        }
        while (ReadPart()) {
        }
        return std::move(m_wire);
    }
    void Abort()
    {
        if (m_socket.Get() >= 0) {
            shutdown(m_socket.Get(), SHUT_RDWR);
            m_socket.Close();
        }
    }

private:
    bool ReadPart()
    {
        std::array<char, 64 * 1024> bytes{};
        for (;;) {
            const auto count = recv(m_socket.Get(), bytes.data(), bytes.size(), 0);
            if (count > 0) {
                m_wire.append(bytes.data(), static_cast<std::size_t>(count));
                return true;
            }
            if (count == 0 || (count < 0 && errno == ECONNRESET)) {
                return false;
            }
            if (errno != EINTR) {
                throw std::runtime_error("发送测试等待服务端断连超时");
            }
        }
    }
    dcp::file::UniqueFileDescriptor m_socket;
    std::string m_wire;
};

dcp::GatewayHttpResponse ResultResponse(dcp::JobResultResources& resources, std::string_view bytes)
{
    auto owner = resources.CreateReservation();
    auto received = owner->Receive(bytes.size(), bytes.size(), std::chrono::steady_clock::now() + 5s);
    if (const auto* failure = std::get_if<dcp::JobResultReceiveFailure>(&received)) {
        throw std::runtime_error("测试根结果接纳失败：" + failure->message);
    }
    auto receiver = std::get<dcp::payload::PayloadReceiver>(std::move(received));
    for (std::size_t offset = 0; offset < bytes.size(); offset += dcp::payload::kChunkBytes) {
        if (const auto failure = receiver.Write(bytes.substr(offset, dcp::payload::kChunkBytes))) {
            throw std::runtime_error("测试根结果写入失败：" + failure->message);
        }
    }
    auto finished = receiver.Finish();
    if (const auto* failure = std::get_if<dcp::storage::FileFailure>(&finished)) {
        throw std::runtime_error("测试根结果提交失败：" + failure->message);
    }
    dcp::GatewayHttpResponse response;
    response.contentType = "application/octet-stream";
    response.body = dcp::JobResult(std::move(owner), std::get<dcp::payload::Payload>(std::move(finished)));
    return response;
}

class HttpSendingTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_port = dcp::test::AllocateAvailablePort();
        ASSERT_GT(m_port, 0);
        static std::atomic<unsigned> sequence{0};
        m_directory = std::filesystem::temp_directory_path() /
                      ("dcp-http-sending-" + std::to_string(getpid()) + "-" + std::to_string(++sequence));
        dcp::storage::FileStoreOptions options;
        options.directory = m_directory;
        options.maxTotalSize = 128 * kMiB;
        options.maxFileSize = 32 * kMiB;
        options.minFreeSize = 0;
        m_files = std::make_shared<dcp::storage::FileStore>(options);
    }
    void TearDown() override
    {
        m_files.reset();
        std::error_code error;
        std::filesystem::remove_all(m_directory, error);
    }
    dcp::HttpServerOptions Options() const
    {
        dcp::HttpServerOptions options;
        options.listenAddress = "127.0.0.1";
        options.maxConcurrency = 8;
        return options;
    }
    static bool Empty(const dcp::JobResultResourceSnapshot& snapshot)
    {
        return snapshot.hotBytes == 0 && snapshot.hotEntries == 0 && snapshot.cold.usedSize == 0 &&
               snapshot.cold.activeReaders == 0 && snapshot.cold.entries == 0;
    }
    std::filesystem::path ResultFile() const
    {
        for (const auto& entry : std::filesystem::directory_iterator(m_directory)) {
            if (entry.path().extension() == ".bin") {
                return entry.path();
            }
        }
        throw std::runtime_error("测试临时结果文件不存在");
    }
    int m_port = 0;
    std::filesystem::path m_directory;
    std::shared_ptr<dcp::storage::FileStore> m_files;
};

TEST_F(HttpSendingTest, HotAndColdResultsPreserveEveryByteAcrossMultipleChunks)
{
    std::string bytes(2 * kMiB + 137, '\0');
    for (std::size_t index = 0; index < bytes.size(); ++index) {
        bytes[index] = static_cast<char>(index % 251);
    }
    for (const std::size_t hotEntries : {0U, 1U}) {
        SCOPED_TRACE(hotEntries);
        dcp::JobResultResources resources(m_files, hotEntries, 4 * kMiB);
        dcp::HttpServer server(Options(), [&](dcp::GatewayHttpRequest) { return ResultResponse(resources, bytes); });
        const auto port = dcp::test::AllocateAvailablePort();
        ASSERT_TRUE(server.Start(port));
        dcp::test::HttpClient client("127.0.0.1", port, 10000);
        const auto reply = client.Request(brpc::HTTP_METHOD_POST, std::string(kCalculatePath), "", "application/json");
        if (!reply.response) {
            FAIL() << reply.transportError;
        }
        EXPECT_EQ(reply.response->statusCode, 200);
        EXPECT_EQ(reply.response->body, bytes);
        EXPECT_EQ(reply.response->HeaderValue("Transfer-Encoding"), "chunked");
        EXPECT_TRUE(reply.response->HeaderValue("Content-Length").empty());
        server.Stop();
        server.Join();
        EXPECT_TRUE(Empty(resources.Snapshot()));
        EXPECT_EQ(server.SendSnapshot().bufferedBytes, 0U);
    }
}

TEST_F(HttpSendingTest, FourSlowClientsKeepBoundedWindowsAndDoNotBlockTheFifthFastResponse)
{
    SocketBackpressure backpressure;
    const std::string slowBytes(8 * kMiB, 's');
    const std::string fastBytes(4096, 'f');
    dcp::JobResultResources resources(m_files, 4, 32 * kMiB);
    std::atomic<unsigned> hotReplies{0};
    dcp::HttpServer server(Options(), [&](dcp::GatewayHttpRequest request) {
        const bool fastCall = request.body == "fast";
        auto response = ResultResponse(resources, fastCall ? fastBytes : slowBytes);
        if (!fastCall && std::get<dcp::JobResult>(response.body).IsMemory()) {
            ++hotReplies;
        }
        return response;
    });
    ASSERT_TRUE(server.Start(m_port));
    std::vector<std::unique_ptr<SlowConnection>> clients;
    for (unsigned index = 0; index < 4; ++index) {
        auto connection = std::make_unique<SlowConnection>(m_port);
        connection->Submit();
        const auto headers = connection->ReadHeaders();
        ASSERT_NE(headers.find("transfer-encoding: chunked"), std::string::npos);
        EXPECT_EQ(headers.find("content-length:"), std::string::npos);
        clients.push_back(std::move(connection));
    }
    ASSERT_TRUE(dcp::test::PollUntil([&] { return server.SendSnapshot().activeSenders == 4; }));
    EXPECT_EQ(hotReplies.load(), 4U);
    EXPECT_LE(server.SendSnapshot().bufferedBytes, 4 * 2 * kMiB);
    // 不消费正文形成真实门闩；工作集降冷和文件租约由生产快照证明。
    ASSERT_TRUE(dcp::test::PollUntil([&] {
        const auto snapshot = resources.Snapshot();
        return snapshot.hotBytes == 0 && snapshot.hotEntries == 0 && snapshot.cold.activeReaders == 4;
    }));
    dcp::test::HttpClient fast("127.0.0.1", m_port, 2000);
    const auto reply = fast.Request(brpc::HTTP_METHOD_POST, std::string(kCalculatePath), "fast", "application/json");
    if (!reply.response) {
        FAIL() << reply.transportError;
    }
    EXPECT_EQ(reply.response->statusCode, 200);
    EXPECT_EQ(reply.response->body, fastBytes);
    ASSERT_TRUE(dcp::test::PollUntil([&] {
        return server.SendSnapshot().activeSenders == 4 && resources.Snapshot().hotBytes == 0;
    }));
    EXPECT_LE(server.SendSnapshot().bufferedBytes, 4 * 2 * kMiB);
    clients.clear();
    ASSERT_TRUE(dcp::test::PollUntil([&] {
        return server.SendSnapshot().activeSenders == 0 && Empty(resources.Snapshot());
    }));
    server.Stop();
    server.Join();
    EXPECT_EQ(server.SendSnapshot().bufferedBytes, 0U);
}

TEST_F(HttpSendingTest, ThirtyTwoSlowClientsStayWithinActualResourceBoundsAndStopTheirSendingTails)
{
    SocketBackpressure backpressure;
    constexpr std::size_t clientCount = 32;
    const std::string bytes(3 * kMiB, 'l');
    dcp::JobResultResources resources(m_files, 4, 1024 * kMiB);
    auto options = Options();
    options.maxConcurrency = clientCount;
    dcp::HttpServer server(options, [&](dcp::GatewayHttpRequest) { return ResultResponse(resources, bytes); });
    ASSERT_TRUE(server.Start(m_port));
    auto observeMemory = [](std::string_view stage) {
        // Anonymous 是本进程匿名页驻留量，Pss_File 是文件页的比例分摊量，Cached 是整机页缓存；均非 RSS 硬界。
        std::cout << "[发送负载观测] " << stage << "，以下保持 /proc 的 kB 口径（不作为 RSS 硬界）\n";
        for (const auto* path : {"/proc/self/smaps_rollup", "/proc/meminfo"}) {
            std::ifstream input(path);
            std::string line;
            while (std::getline(input, line)) {
                if ((std::string_view(path) == "/proc/self/smaps_rollup" &&
                     (line.starts_with("Anonymous:") || line.starts_with("Pss_File:"))) ||
                    (std::string_view(path) == "/proc/meminfo" && line.starts_with("Cached:"))) {
                    std::cout << path << " " << line << '\n';
                }
            }
        }
    };
    std::mutex observationMutex;
    dcp::JobResultResourceSnapshot peak;
    std::size_t peakWindow = 0;
    auto observeResources = [&] {
        const auto snapshot = resources.Snapshot();
        const auto sending = server.SendSnapshot();
        std::lock_guard guard(observationMutex);
        peak.hotEntries = std::max(peak.hotEntries, snapshot.hotEntries);
        peak.hotBytes = std::max(peak.hotBytes, snapshot.hotBytes);
        peak.cold.usedSize = std::max(peak.cold.usedSize, snapshot.cold.usedSize);
        peakWindow = std::max(peakWindow, sending.bufferedBytes);
    };
    observeMemory("开始前");
    std::jthread sampler([&](std::stop_token stopping) {
        while (!stopping.stop_requested()) {
            observeResources();
            std::this_thread::sleep_for(1ms);
        }
    });
    std::vector<std::unique_ptr<SlowConnection>> clients;
    for (std::size_t index = 0; index < clientCount; ++index) {
        auto connection = std::make_unique<SlowConnection>(m_port);
        connection->Submit();
        clients.push_back(std::move(connection));
    }
    for (const auto& connection : clients) {
        const auto headers = connection->ReadHeaders();
        ASSERT_NE(headers.find(" 200 "), std::string::npos);
        EXPECT_NE(headers.find("transfer-encoding: chunked"), std::string::npos);
        EXPECT_EQ(headers.find("content-length:"), std::string::npos);
    }
    ASSERT_TRUE(dcp::test::PollUntil([&] { return server.SendSnapshot().activeSenders == clientCount; }));
    observeResources();
    ASSERT_TRUE(dcp::test::PollUntil([&] {
        const auto snapshot = resources.Snapshot();
        return snapshot.hotEntries == 0 && snapshot.hotBytes == 0 && snapshot.cold.activeReaders == clientCount &&
               snapshot.cold.entries == 0 && snapshot.cold.usedSize == clientCount * bytes.size();
    }));
    observeMemory("32 个慢连接均已降冷");
    // 先让一半真实客户端断连，再要求 Stop 主动结束其余连接，不借客户端关闭掩盖停止缺陷。
    for (std::size_t index = 0; index < clientCount / 2; ++index) {
        clients[index]->Abort();
    }
    ASSERT_TRUE(dcp::test::PollUntil([&] { return server.SendSnapshot().activeSenders == clientCount / 2; }));
    auto stopped = std::async(std::launch::async, [&] {
        server.Stop();
        server.Join();
    });
    EXPECT_EQ(stopped.wait_for(2s), std::future_status::ready);
    for (const auto& connection : clients) {
        connection->Abort();
    }
    ASSERT_EQ(stopped.wait_for(5s), std::future_status::ready);
    stopped.get();
    sampler.request_stop();
    sampler.join();
    EXPECT_LE(peak.hotEntries, 4U);
    EXPECT_LE(peak.hotBytes, 4 * bytes.size());
    EXPECT_LE(peakWindow, clientCount * 2 * kMiB);
    EXPECT_LE(peak.cold.usedSize, clientCount * bytes.size());
    EXPECT_TRUE(Empty(resources.Snapshot()));
    EXPECT_EQ(server.SendSnapshot().activeSenders, 0U);
    EXPECT_EQ(server.SendSnapshot().bufferedBytes, 0U);
    std::cout << "[发送负载观测] 32 × " << bytes.size() << " bytes；采样峰值 hotEntries=" << peak.hotEntries
              << ", hotBytes=" << peak.hotBytes << ", windowBytes=" << peakWindow
              << ", coldBytes=" << peak.cold.usedSize << "；最终热/冷/发送计数均为零\n";
    observeMemory("全部断连并 Stop/Join 后");
}

TEST_F(HttpSendingTest, TruncatingColdFileAfterHeadersAbortsWithoutAChunkedSuccessTerminator)
{
    SocketBackpressure backpressure;
    const std::string bytes(8 * kMiB, 'x');
    const std::string smallBytes(4096, 'k');
    dcp::JobResultResources resources(m_files, 0, 0);
    std::atomic<unsigned> calls{0};
    dcp::HttpServer server(Options(), [&](dcp::GatewayHttpRequest) {
        return ResultResponse(resources, ++calls == 1 ? bytes : smallBytes);
    });
    ASSERT_TRUE(server.Start(m_port));
    SlowConnection connection(m_port);
    connection.Submit();
    const auto headers = connection.ReadHeaders();
    ASSERT_NE(headers.find(" 200 "), std::string::npos);
    const auto truncatedFile = ResultFile();
    brpc::ChannelOptions channelOptions;
    channelOptions.protocol = brpc::PROTOCOL_HTTP;
    channelOptions.connection_type = brpc::CONNECTION_TYPE_POOLED;
    channelOptions.timeout_ms = 3000;
    channelOptions.max_retry = 0;
    channelOptions.backup_request_ms = -1;
    brpc::Channel persistent;
    const auto endpoint = "127.0.0.1:" + std::to_string(m_port);
    ASSERT_EQ(persistent.Init(endpoint.c_str(), &channelOptions), 0);
    brpc::Controller before;
    before.http_request().set_method(brpc::HTTP_METHOD_POST);
    before.http_request().set_content_type("application/json");
    before.http_request().uri() = std::string(kCalculatePath);
    persistent.CallMethod(nullptr, &before, nullptr, nullptr, nullptr);
    ASSERT_FALSE(before.Failed()) << before.ErrorText();
    EXPECT_EQ(before.http_response().status_code(), 200);
    EXPECT_EQ(before.response_attachment().to_string(), smallBytes);
    ASSERT_GT(before.local_side().port, 0);
    ASSERT_TRUE(dcp::test::PollUntil([&] {
        return server.SendSnapshot().activeSenders == 1 && m_files->Snapshot().activeReaders == 1;
    }));
    std::filesystem::resize_file(truncatedFile, 0);
    const auto wire = connection.ReadUntilClosed();
    EXPECT_FALSE(wire.ends_with("\r\n0\r\n\r\n"));
    EXPECT_LT(wire.size(), bytes.size());
    EXPECT_TRUE(dcp::test::PollUntil([&] { return Empty(resources.Snapshot()); }));
    EXPECT_EQ(m_files->Snapshot().readFailures, 1U);
    // 失败只作用于准确旧 socket；同服务的另一条已成功长连接必须继续使用原连接。
    brpc::Controller after;
    after.http_request().set_method(brpc::HTTP_METHOD_POST);
    after.http_request().set_content_type("application/json");
    after.http_request().uri() = std::string(kCalculatePath);
    persistent.CallMethod(nullptr, &after, nullptr, nullptr, nullptr);
    ASSERT_FALSE(after.Failed()) << after.ErrorText();
    EXPECT_EQ(after.http_response().status_code(), 200);
    EXPECT_EQ(after.response_attachment().to_string(), smallBytes);
    EXPECT_EQ(after.local_side(), before.local_side());
    EXPECT_TRUE(dcp::test::PollUntil([&] { return Empty(resources.Snapshot()); }));
    server.Stop();
    server.Join();
    EXPECT_EQ(server.SendSnapshot().activeSenders, 0U);
    EXPECT_EQ(server.SendSnapshot().bufferedBytes, 0U);
}

TEST_F(HttpSendingTest, StopCanAbortTheSocketAfterTheWholeResultHasEnteredOneSendingBlock)
{
    SocketBackpressure backpressure;
    // 一个块就能接管完整正文，但小接收窗口仍让最后 IOBuf 借用停留在准确 socket 上。
    const std::string bytes(512 * 1024, 'p');
    for (const std::size_t hotEntries : {0U, 1U}) {
        SCOPED_TRACE(hotEntries);
        dcp::JobResultResources resources(m_files, hotEntries, kMiB);
        dcp::HttpServer server(Options(), [&](dcp::GatewayHttpRequest) { return ResultResponse(resources, bytes); });
        const auto port = dcp::test::AllocateAvailablePort();
        ASSERT_TRUE(server.Start(port));
        SlowConnection connection(port);
        connection.Submit();
        ASSERT_NE(connection.ReadHeaders().find(" 200 "), std::string::npos);
        ASSERT_TRUE(dcp::test::PollUntil([&] { return server.SendSnapshot().bufferedBytes != 0; }));
        EXPECT_FALSE(dcp::test::PollUntil([&] { return Empty(resources.Snapshot()); }, 150));
        EXPECT_EQ(server.SendSnapshot().activeSenders, 1U);
        auto stopped = std::async(std::launch::async, [&] {
            server.Stop();
            server.Join();
        });
        EXPECT_EQ(stopped.wait_for(2s), std::future_status::ready);
        // 仅为失败路径兜底，不能用客户端断连使上面的主动停止断言通过。
        connection.Abort();
        ASSERT_EQ(stopped.wait_for(5s), std::future_status::ready);
        stopped.get();
        EXPECT_TRUE(Empty(resources.Snapshot()));
        EXPECT_EQ(server.SendSnapshot().activeSenders, 0U);
        EXPECT_EQ(server.SendSnapshot().bufferedBytes, 0U);
    }
}

TEST_F(HttpSendingTest, StopAndDisconnectReleaseTheActualHotAndColdSendingTails)
{
    SocketBackpressure backpressure;
    const std::string bytes(8 * kMiB, 't');
    for (const std::size_t hotEntries : {0U, 1U}) {
        for (const bool stopBeforeDisconnect : {false, true}) {
            SCOPED_TRACE(hotEntries);
            SCOPED_TRACE(stopBeforeDisconnect);
            dcp::JobResultResources resources(m_files, hotEntries, 16 * kMiB);
            dcp::HttpServer server(Options(), [&](dcp::GatewayHttpRequest) {
                return ResultResponse(resources, bytes);
            });
            const auto port = dcp::test::AllocateAvailablePort();
            ASSERT_TRUE(server.Start(port));
            SlowConnection connection(port);
            connection.Submit();
            ASSERT_NE(connection.ReadHeaders().find(" 200 "), std::string::npos);
            ASSERT_TRUE(dcp::test::PollUntil([&] { return server.SendSnapshot().activeSenders == 1; }));
            EXPECT_LE(server.SendSnapshot().bufferedBytes, 2 * kMiB);
            if (stopBeforeDisconnect) {
                server.Stop();
            }
            // Stop 不伪造 socket 尾部已退出；撤销客户端门闩后再验证资源与 Join 的真实收敛。
            connection.Abort();
            EXPECT_TRUE(dcp::test::PollUntil([&] {
                return server.SendSnapshot().activeSenders == 0 && Empty(resources.Snapshot());
            }));
            server.Stop();
            server.Join();
            EXPECT_TRUE(Empty(resources.Snapshot()));
            EXPECT_EQ(server.SendSnapshot().activeSenders, 0U);
            EXPECT_EQ(server.SendSnapshot().bufferedBytes, 0U);
        }
    }
}
}  // namespace
