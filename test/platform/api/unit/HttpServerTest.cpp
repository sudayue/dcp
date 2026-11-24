/** @brief 独立 brpc HTTP 监听、头阶段接纳、渐进正文与真实结果发送尾部回归。 */

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <future>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <poll.h>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>

#include <arpa/inet.h>
#include <brpc/controller.h>
#include <brpc/progressive_reader.h>
#include <gflags/gflags.h>
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include <sys/socket.h>
#include <unistd.h>

#include "api/HttpError.h"
#include "api/HttpServer.h"
#include "api/HttpTypes.h"
#include "infra/storage/FileStore.h"
#include "job/JobTable.h"
#include "support/HttpClient.h"
#include "support/JobTestSupport.h"
#include "support/PortUtils.h"
#include "support/TestHelpers.h"

namespace brpc {
DECLARE_int64(socket_max_unwritten_bytes);
DECLARE_int32(socket_send_buffer_size);
DECLARE_uint64(max_body_size);
}  // namespace brpc

namespace {
using namespace std::chrono_literals;
using dcp::GatewayHttpRequest;
using dcp::GatewayHttpResponse;

constexpr std::string_view kSubmitPath = "/api/dcp/v4/plugins/test.input/calculate";
constexpr std::string_view kJobPath = "/api/dcp/v4/jobs/55a410eb-26c6-41f3-bd49-530618003594";
constexpr std::string_view kResultPath = "/api/dcp/v4/jobs/55a410eb-26c6-41f3-bd49-530618003594/result";

/** @brief 原始 TCP 连接用于验证复用、半包与 chunked；不自动重试或重连。 */
class RawHttpConnection final
{
public:
    explicit RawHttpConnection(int port, int receiveBuffer = 0, std::chrono::milliseconds socketTimeout = 3s)
        : m_socket(socket(AF_INET, SOCK_STREAM, 0))
    {
        if (m_socket < 0) {
            throw std::runtime_error("测试 HTTP socket 创建失败");
        }
        if (receiveBuffer > 0 &&
            setsockopt(m_socket, SOL_SOCKET, SO_RCVBUF, &receiveBuffer, sizeof(receiveBuffer)) != 0) {
            close(m_socket);
            m_socket = -1;
            throw std::runtime_error("测试 HTTP socket 接收缓冲配置失败");
        }
        timeval timeout{};
        timeout.tv_sec = socketTimeout.count() / 1000;
        timeout.tv_usec = socketTimeout.count() % 1000 * 1000;
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_port = htons(static_cast<std::uint16_t>(port));
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (setsockopt(m_socket, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) != 0 ||
            setsockopt(m_socket, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout)) != 0 ||
            connect(m_socket, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0) {
            close(m_socket);
            m_socket = -1;
            throw std::runtime_error("测试 HTTP socket 连接或超时配置失败");
        }
    }

    ~RawHttpConnection()
    {
        if (m_socket >= 0) {
            shutdown(m_socket, SHUT_RDWR);
            close(m_socket);
        }
    }
    RawHttpConnection(const RawHttpConnection&) = delete;
    RawHttpConnection& operator=(const RawHttpConnection&) = delete;

    void Send(std::string_view bytes)
    {
        while (!bytes.empty()) {
            const auto sent = send(m_socket, bytes.data(), bytes.size(), MSG_NOSIGNAL);
            if (sent < 0 && errno == EINTR) {
                continue;
            }
            if (sent <= 0) {
                throw std::runtime_error("测试 HTTP 请求发送失败");
            }
            bytes.remove_prefix(static_cast<std::size_t>(sent));
        }
    }

    void EndInput() { shutdown(m_socket, SHUT_WR); }

    void Abort()
    {
        if (m_socket >= 0) {
            shutdown(m_socket, SHUT_RDWR);
            close(m_socket);
            m_socket = -1;
        }
    }

    bool HasIncomingData(std::chrono::milliseconds timeout) const
    {
        pollfd descriptor{m_socket, POLLIN, 0};
        const auto result = poll(&descriptor, 1, static_cast<int>(timeout.count()));
        if (result < 0) {
            throw std::runtime_error("测试 HTTP socket 等待失败");
        }
        return result > 0;
    }

    std::string ReadResponse(bool headOnly = false)
    {
        std::string output;
        std::array<char, 4096> buffer{};
        for (;;) {
            const auto received = recv(m_socket, buffer.data(), buffer.size(), 0);
            if (received > 0) {
                output.append(buffer.data(), static_cast<std::size_t>(received));
                if ((headOnly && output.find("\r\n\r\n") != std::string::npos) || ResponseComplete(output)) {
                    return output;
                }
                continue;
            }
            if (received == 0 || (received < 0 && errno == ECONNRESET)) {
                if (!output.empty() && !ResponseComplete(output, true)) {
                    throw std::runtime_error("测试 HTTP 响应在完整帧到达前结束");
                }
                return output;
            }
            if (errno != EINTR) {
                throw std::runtime_error("测试 HTTP 响应读取超时或失败");
            }
        }
    }

    /** @brief 读中永久错误必须由服务端结束连接；不能用客户端主动关闭代替排空证据。 */
    std::string ReadUntilClosed()
    {
        std::string output;
        std::array<char, 4096> buffer{};
        for (;;) {
            const auto received = recv(m_socket, buffer.data(), buffer.size(), 0);
            if (received > 0) {
                output.append(buffer.data(), static_cast<std::size_t>(received));
                continue;
            }
            if (received == 0 || (received < 0 && errno == ECONNRESET)) {
                return output;
            }
            if (errno != EINTR) {
                throw std::runtime_error("测试 HTTP 连接未在期限内结束");
            }
        }
    }

private:
    static std::size_t ParseLength(std::string_view value, int base)
    {
        std::size_t length = 0;
        const auto parsed = std::from_chars(value.data(), value.data() + value.size(), length, base);
        if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size()) {
            throw std::runtime_error("测试 HTTP 响应长度字段无效");
        }
        return length;
    }

    static bool ResponseComplete(std::string_view response, bool endOfInput = false)
    {
        const auto headerEnd = response.find("\r\n\r\n");
        if (headerEnd == std::string_view::npos) {
            if (response.size() > 64 * 1024) {
                throw std::runtime_error("测试 HTTP 响应头超过限制");
            }
            return false;
        }
        std::optional<std::size_t> contentLength;
        bool chunked = false;
        auto cursor = response.find("\r\n") + 2;
        while (cursor < headerEnd) {
            const auto lineEnd = response.find("\r\n", cursor);
            const auto separator = response.find(':', cursor);
            if (separator == std::string_view::npos || separator > lineEnd) {
                throw std::runtime_error("测试 HTTP 响应头字段无效");
            }
            std::string key(response.substr(cursor, separator - cursor));
            std::transform(key.begin(), key.end(), key.begin(), [](unsigned char value) {
                return static_cast<char>(std::tolower(value));
            });
            auto value = response.substr(separator + 1, lineEnd - separator - 1);
            while (!value.empty() && value.front() == ' ') {
                value.remove_prefix(1);
            }
            while (!value.empty() && value.back() == ' ') {
                value.remove_suffix(1);
            }
            if (key == "content-length") {
                contentLength = ParseLength(value, 10);
            } else if (key == "transfer-encoding") {
                chunked = value == "chunked";
            }
            cursor = lineEnd + 2;
        }
        cursor = headerEnd + 4;
        if (!chunked) {
            if (contentLength) {
                return response.size() - cursor >= *contentLength;
            }
            // brpc 解析器拒绝响应没有 Content-Length；这种合法 close framing 只能由真实 EOF 定界。
            return endOfInput;
        }
        for (;;) {
            const auto sizeEnd = response.find("\r\n", cursor);
            if (sizeEnd == std::string_view::npos) {
                return false;
            }
            auto sizeField = response.substr(cursor, sizeEnd - cursor);
            const auto extension = sizeField.find(';');
            if (extension != std::string_view::npos) {
                sizeField = sizeField.substr(0, extension);
            }
            const auto length = ParseLength(sizeField, 16);
            cursor = sizeEnd + 2;
            if (length == 0) {
                // 终止块之后仍须收到空 trailer 行，或完整的 trailer 字段及空行。
                return response.substr(cursor, 2) == "\r\n" ||
                       response.find("\r\n\r\n", cursor) != std::string_view::npos;
            }
            if (length > response.size() - cursor || response.size() - cursor - length < 2) {
                return false;
            }
            cursor += length;
            if (response.substr(cursor, 2) != "\r\n") {
                throw std::runtime_error("测试 HTTP 响应 chunked 边界无效");
            }
            cursor += 2;
        }
    }

    int m_socket = -1;
};

/** @brief 降低真实 TCP 写队列阈值；测试退出后恢复进程设置，避免依赖大文件挤满默认队列。 */
class SocketWriteLimits final
{
public:
    SocketWriteLimits()
        : m_maxUnwrittenBytes(brpc::FLAGS_socket_max_unwritten_bytes)
        , m_sendBufferSize(brpc::FLAGS_socket_send_buffer_size)
    {
        brpc::FLAGS_socket_max_unwritten_bytes = 32 * 1024;
        brpc::FLAGS_socket_send_buffer_size = 4 * 1024;
    }

    ~SocketWriteLimits()
    {
        brpc::FLAGS_socket_max_unwritten_bytes = m_maxUnwrittenBytes;
        brpc::FLAGS_socket_send_buffer_size = m_sendBufferSize;
    }
    SocketWriteLimits(const SocketWriteLimits&) = delete;
    SocketWriteLimits& operator=(const SocketWriteLimits&) = delete;

private:
    std::int64_t m_maxUnwrittenBytes;
    int m_sendBufferSize;
};

/** @brief 临时收紧 brpc 解析器上限；验证实际接收保护，退出后恢复进程设置。 */
class BodyParserLimit final
{
public:
    explicit BodyParserLimit(std::uint64_t limit)
        : m_previousLimit(brpc::FLAGS_max_body_size)
    {
        brpc::FLAGS_max_body_size = limit;
    }
    ~BodyParserLimit() { brpc::FLAGS_max_body_size = m_previousLimit; }
    BodyParserLimit(const BodyParserLimit&) = delete;
    BodyParserLimit& operator=(const BodyParserLimit&) = delete;

private:
    std::uint64_t m_previousLimit;
};

std::string SubmitHeaders(std::size_t length)
{
    return "POST " + std::string(kSubmitPath) +
           " HTTP/1.1\r\nHost: localhost\r\nContent-Type: application/json\r\nContent-Length: " +
           std::to_string(length) + "\r\nConnection: close\r\n\r\n";
}

std::string ChunkedHeaders()
{
    return "POST " + std::string(kSubmitPath) +
           " HTTP/1.1\r\nHost: localhost\r\nContent-Type: application/json\r\n"
           "Transfer-Encoding: chunked\r\nConnection: close\r\n\r\n";
}

GatewayHttpResponse Reply(std::string body)
{
    GatewayHttpResponse output;
    output.contentType = "application/octet-stream";
    output.body = std::move(body);
    return output;
}

GatewayHttpResponse ResultReply(std::string bytes)
{
    GatewayHttpResponse response;
    response.contentType = "application/octet-stream";
    response.body = dcp::JobResult(dcp::payload::Payload(std::move(bytes)));
    return response;
}

class HandlerGate final
{
public:
    void Wait()
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        m_entered = true;
        m_changed.notify_all();
        m_changed.wait(lock, [this] { return m_released; });
    }

    bool WaitForEntry()
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        return m_changed.wait_for(lock, 2s, [this] { return m_entered; });
    }

    void Release()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_released = true;
        m_changed.notify_all();
    }

private:
    std::mutex m_mutex;
    std::condition_variable m_changed;
    bool m_entered = false;
    bool m_released = false;
};

class HttpServerTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_port = dcp::test::AllocateAvailablePort();
        ASSERT_GT(m_port, 0) << "无法分配回环测试端口";
        static std::atomic<unsigned> sequence{0};
        m_directory = std::filesystem::temp_directory_path() /
                      ("dcp-http-server-" + std::to_string(getpid()) + "-" + std::to_string(++sequence));
    }

    void TearDown() override
    {
        std::error_code error;
        std::filesystem::remove_all(m_directory, error);
    }

    dcp::HttpServerOptions Options() const
    {
        dcp::HttpServerOptions options;
        options.listenAddress = "127.0.0.1";
        return options;
    }

    dcp::storage::FileStoreOptions ResultOptions() const
    {
        dcp::storage::FileStoreOptions options;
        options.directory = m_directory;
        options.maxTotalSize = 4 * 1024 * 1024;
        options.maxFileSize = 2 * 1024 * 1024;
        options.minFreeSize = 0;
        return options;
    }

    int m_port = 0;
    std::filesystem::path m_directory;
};

TEST_F(HttpServerTest, StartStopJoinAndReadyFollowOneGeneration)
{
    dcp::HttpServer server(Options());
    server.SetReady(false);
    ASSERT_TRUE(server.Start(m_port));
    EXPECT_FALSE(server.Start(m_port));
    dcp::test::HttpClient client("127.0.0.1", m_port);
    auto result = client.Request(brpc::HTTP_METHOD_GET, "/api/dcp/v4/status");
    if (!result.response.has_value()) {
        FAIL() << "result.response 应包含完整 HTTP 响应";
    }
    EXPECT_EQ(result.response->statusCode, 503);
    server.SetReady(true);
    result = client.Request(brpc::HTTP_METHOD_GET, "/api/dcp/v4/status");
    if (!result.response.has_value()) {
        FAIL() << "result.response 应包含完整 HTTP 响应";
    }
    EXPECT_EQ(result.response->statusCode, 200);
    server.SetReady(false);
    result = client.Request(brpc::HTTP_METHOD_HEAD, "/api/dcp/v4/status");
    if (!result.response.has_value()) {
        FAIL() << "result.response 应包含完整 HTTP 响应";
    }
    EXPECT_EQ(result.response->statusCode, 503);
    EXPECT_TRUE(result.response->body.empty());
    server.Stop();
    server.Join();
    server.Stop();
    server.Join();
    EXPECT_FALSE(server.Start(m_port));
}

TEST_F(HttpServerTest, Http10ResultUsesServerCloseFramingAndPreservesTheRawBody)
{
    std::string bytes(2 * 1024 * 1024 + 137, '\0');
    for (std::size_t index = 0; index < bytes.size(); ++index) {
        bytes[index] = static_cast<char>(index % 251);
    }
    std::atomic<unsigned> calls{0};
    dcp::HttpServer server(Options(), [&](GatewayHttpRequest request) {
        ++calls;
        EXPECT_EQ(request.body, "{}");
        return ResultReply(bytes);
    });
    ASSERT_TRUE(server.Start(m_port));
    RawHttpConnection connection(m_port);
    // 即使请求复用，HTTP/1.0渐进结果仍由服务端真实EOF定界，不能发送chunked尾块。
    connection.Send(
        "POST " + std::string(kSubmitPath) +
        " HTTP/1.0\r\nHost: localhost\r\nContent-Type: application/json\r\n"
        "Content-Length: 2\r\nConnection: keep-alive\r\n\r\n{}"
    );
    const auto wire = connection.ReadUntilClosed();
    const auto headerEnd = wire.find("\r\n\r\n");
    ASSERT_NE(headerEnd, std::string::npos);
    EXPECT_TRUE(wire.starts_with("HTTP/1.0 200 "));
    auto headers = wire.substr(0, headerEnd + 4);
    std::ranges::transform(headers, headers.begin(), [](unsigned char value) {
        return static_cast<char>(std::tolower(value));
    });
    EXPECT_EQ(headers.find("content-length:"), std::string::npos);
    EXPECT_EQ(headers.find("transfer-encoding:"), std::string::npos);
    EXPECT_EQ(wire.substr(headerEnd + 4), bytes);
    EXPECT_EQ(calls.load(), 1U);
    EXPECT_TRUE(dcp::test::PollUntil([&] {
        const auto snapshot = server.SendSnapshot();
        return snapshot.activeSenders == 0 && snapshot.bufferedBytes == 0;
    }));
    server.Stop();
    server.Join();
}

TEST_F(HttpServerTest, StopAndJoinWithoutStartAreSafe)
{
    dcp::HttpServer server(Options());
    server.Stop();
    server.Join();
    server.Stop();
    server.Join();
    EXPECT_FALSE(server.Start(m_port));
}

TEST_F(HttpServerTest, FailedBindCanRetryAfterOccupiedPortIsReleased)
{
    dcp::HttpServer occupied(Options());
    ASSERT_TRUE(occupied.Start(m_port));
    dcp::HttpServer server(Options());
    EXPECT_FALSE(server.Start(m_port));
    occupied.Stop();
    occupied.Join();
    ASSERT_TRUE(server.Start(m_port));
    server.SetReady(true);
    dcp::test::HttpClient client("127.0.0.1", m_port);
    const auto result = client.Request(brpc::HTTP_METHOD_GET, "/api/dcp/v4/status");
    if (!result.response.has_value()) {
        FAIL() << "result.response 应包含完整 HTTP 响应";
    }
    EXPECT_EQ(result.response->statusCode, 200);
}

TEST_F(HttpServerTest, NonLocalListenAddressDoesNotFallBack)
{
    auto options = Options();
    // 文档地址不属于本机，绑定失败不能静默扩大监听范围。
    options.listenAddress = "192.0.2.1";
    dcp::HttpServer server(options);
    EXPECT_FALSE(server.Start(m_port));
    server.Stop();
    server.Join();
}

TEST_F(HttpServerTest, InvalidResourcePoliciesAreRejectedBeforeListening)
{
    auto options = Options();
    options.maxConcurrency = 0;
    EXPECT_THROW(dcp::HttpServer server(options), std::invalid_argument);
    options = Options();
    options.payloadMaxLength = 0;
    EXPECT_THROW(dcp::HttpServer server(options), std::invalid_argument);
    options = Options();
    options.payloadMaxLength = 4U * 1024 * 1024 + 1;
    EXPECT_THROW(dcp::HttpServer server(options), std::invalid_argument);
    options = Options();
    options.maxBufferedPayloadSize = options.payloadMaxLength - 1;
    EXPECT_THROW(dcp::HttpServer server(options), std::invalid_argument);
    options = Options();
    options.idleTimeout = 1001ms;
    EXPECT_THROW(dcp::HttpServer server(options), std::invalid_argument);
    options = Options();
    EXPECT_EQ(options.receiveTimeout, 60s);
    options.receiveTimeout = 0ms;
    EXPECT_THROW(dcp::HttpServer server(options), std::invalid_argument);
    options.receiveTimeout = -1ms;
    EXPECT_THROW(dcp::HttpServer server(options), std::invalid_argument);
    options.receiveTimeout = std::chrono::milliseconds(std::numeric_limits<int>::max()) + 1ms;
    EXPECT_THROW(dcp::HttpServer server(options), std::invalid_argument);
}

TEST_F(HttpServerTest, PolicyDiagnosticsNameTheInvalidFieldAndItsLimit)
{
    auto options = Options();
    options.maxBufferedPayloadSize = options.payloadMaxLength - 1;
    try {
        dcp::HttpServer server(options);
        FAIL() << "HTTP 正文预算关系非法时必须拒绝构造";
    } catch (const std::invalid_argument& error) {
        const std::string message = error.what();
        EXPECT_NE(message.find("maxBufferedPayloadSize"), std::string::npos);
        EXPECT_NE(message.find("payloadMaxLength"), std::string::npos);
    }
    options = Options();
    options.idleTimeout = 1001ms;
    try {
        dcp::HttpServer server(options);
        FAIL() << "HTTP 空闲期限不是整秒时必须拒绝构造";
    } catch (const std::invalid_argument& error) {
        const std::string message = error.what();
        EXPECT_NE(message.find("idleTimeout"), std::string::npos);
        EXPECT_NE(message.find("整数秒"), std::string::npos);
    }
}

TEST_F(HttpServerTest, OrdinaryServicesPreserveRoutesAndRejectDefaultMethodAliases)
{
    std::atomic<int> calls{0};
    dcp::HttpServer server(Options(), [&calls](GatewayHttpRequest) {
        ++calls;
        return Reply("ok");
    });
    server.SetReady(true);
    ASSERT_TRUE(server.Start(m_port));
    dcp::test::HttpClient client("127.0.0.1", m_port);
    const std::array<std::string_view, 4> paths{
        "/api/dcp/v4/plugins", "/api/dcp/v4/plugins/test.input", "/api/dcp/v4/metrics", "/api/dcp/v4/status"
    };
    for (const auto path : paths) {
        SCOPED_TRACE(path);
        const auto get = client.Request(brpc::HTTP_METHOD_GET, std::string(path));
        if (!get.response.has_value()) {
            FAIL() << get.transportError;
        }
        EXPECT_EQ(get.response->statusCode, 200);
        const auto head = client.Request(brpc::HTTP_METHOD_HEAD, std::string(path));
        if (!head.response.has_value()) {
            FAIL() << head.transportError;
        }
        EXPECT_EQ(head.response->statusCode, 200);
        EXPECT_TRUE(head.response->body.empty());
    }
    const auto beforeInvalid = calls.load();
    for (const auto* path :
         {"/status", "/api/dcp/v4/status/", "/api/dcp/v4/status/extra", "/api/default_method", "/status/default_method",
          "/status/extra", "/dcp.platform.http.api/default_method", "/dcp.platform.http.status/default_method",
          "/api/dcp/v3/plugins", "/api/dcp/v4/jobs/not-a-uuid", kJobPath.data(), kResultPath.data(),
          "/api/dcp/v4/plugins/test.input/calculate/extra", "/api/dcp/v4/metrics/extra", "/api/dcp/v4/plugins/"}) {
        SCOPED_TRACE(path);
        const auto result = client.Request(brpc::HTTP_METHOD_GET, path);
        if (!result.response.has_value()) {
            FAIL() << result.transportError;
        }
        EXPECT_EQ(result.response->statusCode, 404);
    }
    EXPECT_EQ(calls.load(), beforeInvalid);
    const auto wrongSubmit = client.Request(brpc::HTTP_METHOD_GET, std::string(kSubmitPath));
    if (!wrongSubmit.response.has_value()) {
        FAIL() << wrongSubmit.transportError;
    }
    EXPECT_EQ(wrongSubmit.response->statusCode, 405);
    EXPECT_EQ(wrongSubmit.response->HeaderValue("Allow"), "POST");
    const auto wrongQuery = client.Request(brpc::HTTP_METHOD_POST, std::string(kJobPath));
    if (!wrongQuery.response.has_value()) {
        FAIL() << wrongQuery.transportError;
    }
    EXPECT_EQ(wrongQuery.response->statusCode, 404);
    const auto wrongProbe = client.Request(brpc::HTTP_METHOD_POST, "/api/dcp/v4/status");
    if (!wrongProbe.response.has_value()) {
        FAIL() << wrongProbe.transportError;
    }
    EXPECT_EQ(wrongProbe.response->statusCode, 405);
    EXPECT_EQ(wrongProbe.response->HeaderValue("Allow"), "GET, HEAD");
    EXPECT_EQ(calls.load(), beforeInvalid);
}

TEST_F(HttpServerTest, SequentialRequestsReuseSameConnection)
{
    dcp::HttpServer server(Options(), [](GatewayHttpRequest request) {
        auto response = Reply("ok");
        if (request.route.action == dcp::HttpAction::kInvokePlugin) {
            response.status = 400;
            response.contentType = "application/json";
            response.body = R"({"error_code":201,"error_message":"测试拒绝"})";
        }
        return response;
    });
    server.SetReady(true);
    ASSERT_TRUE(server.Start(m_port));
    struct RequestCase
    {
        std::string_view method;
        std::string_view path;
        int expectedStatus;
    };
    const std::array<RequestCase, 5> cases{
        {{"GET", "/api/dcp/v4/status", 200},
         {"GET", "/api/dcp/v4/plugins", 200},
         {"GET", "/api/dcp/v4/plugins/test.input", 200},
         {"GET", "/api/dcp/v4/metrics", 200},
         {"POST", kSubmitPath, 400}}
    };
    RawHttpConnection connection(m_port);
    for (int iteration = 0; iteration < 4; ++iteration) {
        for (const auto& item : cases) {
            SCOPED_TRACE(item.path);
            // 交替省略 Connection 和显式 keep-alive，整个循环只创建一次 socket。
            const std::string connectionHeader = iteration % 2 == 0 ? "" : "Connection: keep-alive\r\n";
            connection.Send(
                std::string(item.method) + " " + std::string(item.path) +
                " HTTP/1.1\r\nHost: localhost\r\nContent-Type: application/json\r\nContent-Length: 0\r\n" +
                connectionHeader + "\r\n"
            );
            const auto response = connection.ReadResponse();
            EXPECT_NE(response.find(" " + std::to_string(item.expectedStatus) + " "), std::string::npos);
            EXPECT_EQ(response.find("Connection: close"), std::string::npos) << response;
        }
    }
    connection.Send("HEAD /api/dcp/v4/status HTTP/1.1\r\nHost: localhost\r\n\r\n");
    EXPECT_NE(connection.ReadResponse(true).find(" 200 "), std::string::npos);
    connection.Send("GET /api/dcp/v4/status HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n");
    EXPECT_NE(connection.ReadResponse().find(" 200 "), std::string::npos);
    EXPECT_TRUE(connection.ReadUntilClosed().empty());
}

TEST_F(HttpServerTest, SplitAndChunkedRequestsKeepConnectionReusable)
{
    dcp::HttpServer server(Options(), [](GatewayHttpRequest request) { return Reply(request.body); });
    ASSERT_TRUE(server.Start(m_port));
    RawHttpConnection connection(m_port);
    for (int iteration = 0; iteration < 3; ++iteration) {
        connection.Send(
            "POST " + std::string(kSubmitPath) +
            " HTTP/1.1\r\nHost: localhost\r\nContent-Type: application/json\r\nContent-Length: 4\r\n\r\n"
        );
        EXPECT_FALSE(connection.HasIncomingData(20ms));
        connection.Send("test");
        EXPECT_NE(connection.ReadResponse().find("\r\n\r\ntest"), std::string::npos);
        connection.Send(
            "POST " + std::string(kSubmitPath) +
            " HTTP/1.1\r\nHost: localhost\r\nContent-Type: application/json\r\nTransfer-Encoding: chunked\r\n\r\n"
        );
        EXPECT_FALSE(connection.HasIncomingData(20ms));
        connection.Send("4\r\nbody\r\n0\r\n\r\n");
        EXPECT_NE(connection.ReadResponse().find("\r\n\r\nbody"), std::string::npos);
    }
}

TEST_F(HttpServerTest, ShortConnectionsSendCompleteResponseThenClose)
{
    const std::string body(256 * 1024, 'x');
    dcp::HttpServer server(Options(), [&body](GatewayHttpRequest) { return Reply(body); });
    ASSERT_TRUE(server.Start(m_port));
    for (const std::string version : {"HTTP/1.0", "HTTP/1.1"}) {
        RawHttpConnection connection(m_port);
        const std::string closeHeader = version == "HTTP/1.1" ? "Connection: close\r\n" : "";
        connection.Send("GET /api/dcp/v4/plugins " + version + "\r\nHost: localhost\r\n" + closeHeader + "\r\n");
        const auto response = connection.ReadResponse();
        const auto headerEnd = response.find("\r\n\r\n");
        ASSERT_NE(headerEnd, std::string::npos);
        EXPECT_EQ(response.substr(headerEnd + 4), body);
        EXPECT_TRUE(connection.ReadUntilClosed().empty());
    }
}

TEST_F(HttpServerTest, DefaultIdleTimeoutClosesUnusedConnection)
{
    const auto options = Options();
    EXPECT_EQ(options.idleTimeout, 5s);
    dcp::HttpServer server(options, [](GatewayHttpRequest) { return Reply("ok"); });
    ASSERT_TRUE(server.Start(m_port));
    RawHttpConnection connection(m_port, 0, 8s);
    connection.Send("GET /api/dcp/v4/status HTTP/1.1\r\nHost: localhost\r\n\r\n");
    EXPECT_NE(connection.ReadResponse().find(" 200 "), std::string::npos);
    const auto begin = std::chrono::steady_clock::now();
    EXPECT_TRUE(connection.ReadUntilClosed().empty());
    EXPECT_GE(std::chrono::steady_clock::now() - begin, 4s);
}

TEST_F(HttpServerTest, MixedFrameworkRoutesAndHttp10KeepAlivePreserveRequestState)
{
    dcp::HttpServer server(Options(), [](GatewayHttpRequest) { return Reply("ok"); });
    ASSERT_TRUE(server.Start(m_port));
    RawHttpConnection connection(m_port);
    for (const std::string path : {"/api/dcp/v4/status", "/missing-service", "/api/dcp/v4/status"}) {
        connection.Send("GET " + path + " HTTP/1.1\r\nHost: localhost\r\n\r\n");
        EXPECT_FALSE(connection.ReadResponse().empty());
    }
    for (int iteration = 0; iteration < 3; ++iteration) {
        connection.Send("GET /api/dcp/v4/status HTTP/1.0\r\nHost: localhost\r\nConnection: keep-alive\r\n\r\n");
        EXPECT_NE(connection.ReadResponse().find(" 200 "), std::string::npos);
    }
}

TEST_F(HttpServerTest, HeaderRejectionClosesWithoutWaitingForUnreadBody)
{
    std::atomic<int> calls{0};
    dcp::HttpServer server(Options(), [&calls](GatewayHttpRequest) {
        ++calls;
        return Reply("unexpected");
    });
    ASSERT_TRUE(server.Start(m_port));
    RawHttpConnection connection(m_port);
    connection.Send(
        "POST " + std::string(kSubmitPath) +
        " HTTP/1.1\r\nHost: localhost\r\nContent-Type: text/plain\r\nContent-Length: 100\r\n\r\n"
    );
    EXPECT_NE(connection.ReadResponse().find(" 415 "), std::string::npos);
    EXPECT_TRUE(connection.ReadUntilClosed().empty());
    EXPECT_EQ(calls.load(), 0);
}

TEST_F(HttpServerTest, ActivityRefreshesConnectionIdleDeadline)
{
    auto options = Options();
    options.idleTimeout = 1s;
    dcp::HttpServer server(options, [](GatewayHttpRequest) { return Reply("ok"); });
    ASSERT_TRUE(server.Start(m_port));
    RawHttpConnection connection(m_port);
    for (int iteration = 0; iteration < 4; ++iteration) {
        connection.Send("GET /api/dcp/v4/status HTTP/1.1\r\nHost: localhost\r\n\r\n");
        EXPECT_NE(connection.ReadResponse().find(" 200 "), std::string::npos);
        EXPECT_FALSE(connection.HasIncomingData(600ms));
    }
    EXPECT_TRUE(connection.ReadUntilClosed().empty());
}

TEST_F(HttpServerTest, ClientProgressiveResponsesRetainPooledAndShortLifecycles)
{
    BodyParserLimit parserLimit(4U * 1024 * 1024);
    const std::string body(5U * 1024 * 1024, 'p');
    dcp::HttpServer server(Options(), [&body](GatewayHttpRequest) { return Reply(body); });
    ASSERT_TRUE(server.Start(m_port));
    class ResponseReader final : public brpc::ProgressiveReader
    {
    public:
        explicit ResponseReader(std::shared_ptr<std::promise<std::string>> completion)
            : m_completion(std::move(completion))
        {
        }
        butil::Status OnReadOnePart(const void* bytes, std::size_t length) override
        {
            m_body.append(static_cast<const char*>(bytes), length);
            return {};
        }
        void OnEndOfMessage(const butil::Status& status) override
        {
            if (status.ok()) {
                m_completion->set_value(std::move(m_body));
            } else {
                m_completion->set_value(status.error_str());
            }
            delete this;
        }

    private:
        std::shared_ptr<std::promise<std::string>> m_completion;
        std::string m_body;
    };
    for (const auto mode : {brpc::CONNECTION_TYPE_POOLED, brpc::CONNECTION_TYPE_SHORT}) {
        brpc::Channel channel;
        brpc::ChannelOptions options;
        options.protocol = brpc::PROTOCOL_HTTP;
        options.connection_type = mode;
        options.max_retry = 0;
        options.timeout_ms = 3000;
        ASSERT_EQ(channel.Init(("127.0.0.1:" + std::to_string(m_port)).c_str(), &options), 0);
        for (int iteration = 0; iteration < 4; ++iteration) {
            auto completion = std::make_shared<std::promise<std::string>>();
            auto future = completion->get_future();
            {
                brpc::Controller controller;
                controller.http_request().uri() = "/api/dcp/v4/plugins";
                controller.response_will_be_read_progressively();
                channel.CallMethod(nullptr, &controller, nullptr, nullptr, nullptr);
                ASSERT_FALSE(controller.Failed()) << controller.ErrorText();
                controller.ReadProgressiveAttachmentBy(new ResponseReader(completion));
                ASSERT_EQ(future.wait_for(3s), std::future_status::ready);
                EXPECT_EQ(future.get(), body);
            }
        }
    }
}

TEST_F(HttpServerTest, PayloadEncodingsPreserveRawBytesWithoutBodyRouting)
{
    struct PayloadCase
    {
        dcp::execution_contract::PayloadEncoding encoding;
        std::string contentType;
        std::string body;
    };
    const std::array<PayloadCase, 4> cases{
        {{dcp::execution_contract::PayloadEncoding::kJson, " \tApPlIcAtIoN/JsOn; ChArSeT=UtF-8\t ",
          " {\"x\": 1, \"text\":\"a b\"}\n"},
         {dcp::execution_contract::PayloadEncoding::kProtobuf, "application/x-protobuf", std::string("\x0a\x03\0xy", 5)
         },
         {dcp::execution_contract::PayloadEncoding::kBinary, "application/octet-stream", std::string("left\0right", 10)
         },
         {dcp::execution_contract::PayloadEncoding::kCbor, " \tAPPLICATION/CBOR\t ", std::string("\xa1\x61x\x00", 4)}}
    };
    std::atomic<int> calls{0};
    dcp::HttpServer server(Options(), [&](GatewayHttpRequest request) {
        ++calls;
        const auto expected = std::find_if(cases.begin(), cases.end(), [&](const PayloadCase& item) {
            return request.inputEncoding == item.encoding;
        });
        EXPECT_NE(expected, cases.end());
        if (expected != cases.end()) {
            EXPECT_EQ(request.body, expected->body);
        }
        return Reply(std::move(request.body));
    });
    ASSERT_TRUE(server.Start(m_port));
    dcp::test::HttpClient client("127.0.0.1", m_port);
    for (const auto& item : cases) {
        SCOPED_TRACE(item.contentType);
        const auto result =
            client.Request(brpc::HTTP_METHOD_POST, std::string(kSubmitPath), item.body, item.contentType);
        if (!result.response.has_value()) {
            FAIL() << result.transportError;
        }
        EXPECT_EQ(result.response->statusCode, 200);
        EXPECT_EQ(result.response->body, item.body);
    }
    EXPECT_EQ(calls.load(), static_cast<int>(cases.size()));
}

TEST_F(HttpServerTest, CompleteBinaryBodyIsOwnedAndDeliveredExactlyOnce)
{
    const std::string body("left\0right", 10);
    std::atomic<int> calls{0};
    dcp::HttpServer server(Options(), [&calls](GatewayHttpRequest request) {
        ++calls;
        EXPECT_EQ(request.inputEncoding, dcp::execution_contract::PayloadEncoding::kBinary);
        EXPECT_EQ(request.route.action, dcp::HttpAction::kInvokePlugin);
        EXPECT_EQ(request.route.pluginId, "test.input");
        return Reply(std::move(request.body));
    });
    ASSERT_TRUE(server.Start(m_port));
    dcp::test::HttpClient client("127.0.0.1", m_port);
    const auto result =
        client.Request(brpc::HTTP_METHOD_POST, std::string(kSubmitPath), body, "application/octet-stream");
    if (!result.response.has_value()) {
        FAIL() << "result.response 应包含完整 HTTP 响应";
    }
    EXPECT_EQ(result.response->statusCode, 200);
    EXPECT_EQ(result.response->body, body);
    EXPECT_EQ(calls.load(), 1);
}

TEST_F(HttpServerTest, ChunkedBodyRequiresCompleteEndMarkerBeforeDelivery)
{
    auto options = Options();
    options.maxConcurrency = 1;
    std::atomic<int> calls{0};
    dcp::HttpServer server(options, [&calls](GatewayHttpRequest request) {
        ++calls;
        return Reply(std::move(request.body));
    });
    ASSERT_TRUE(server.Start(m_port));
    RawHttpConnection connection(m_port);
    connection.Send(ChunkedHeaders() + "3\r\nabc\r\n2\r\nde\r\n");
    EXPECT_FALSE(connection.HasIncomingData(100ms));
    EXPECT_EQ(calls.load(), 0);
    connection.Send("0\r\n\r\n");
    const auto response = connection.ReadResponse();
    EXPECT_NE(response.find(" 200 "), std::string::npos);
    EXPECT_NE(response.find("abcde"), std::string::npos);
    EXPECT_EQ(calls.load(), 1);
}

TEST_F(HttpServerTest, KnownLengthAndChunkedOversizeDoNotReachHandler)
{
    auto options = Options();
    options.payloadMaxLength = 64;
    std::atomic<int> calls{0};
    dcp::HttpServer server(options, [&calls](GatewayHttpRequest request) {
        ++calls;
        return Reply(std::move(request.body));
    });
    ASSERT_TRUE(server.Start(m_port));
    dcp::test::HttpClient client("127.0.0.1", m_port);
    {
        RawHttpConnection known(m_port);
        known.Send(SubmitHeaders(65));
        ASSERT_TRUE(known.HasIncomingData(1s));
        EXPECT_NE(known.ReadResponse().find(" 413 "), std::string::npos);
    }
    RawHttpConnection connection(m_port);
    connection.Send(ChunkedHeaders() + "41\r\n" + std::string(65, 'y') + "\r\n0\r\n\r\n");
    const auto rejected = connection.ReadUntilClosed();
    EXPECT_EQ(rejected.find(" 200 "), std::string::npos);
    EXPECT_EQ(calls.load(), 0);
    const auto result =
        client.Request(brpc::HTTP_METHOD_POST, std::string(kSubmitPath), std::string(64, 'z'), "application/json");
    if (!result.response.has_value()) {
        FAIL() << "result.response 应包含完整 HTTP 响应";
    }
    EXPECT_EQ(result.response->statusCode, 200);
    EXPECT_EQ(result.response->body, std::string(64, 'z'));
    EXPECT_EQ(calls.load(), 1);
}

TEST_F(HttpServerTest, NorthboundFourMiBLimitAppliesToWholeKnownAndChunkedBodies)
{
    constexpr std::size_t kInputLimit = 4U * 1024 * 1024;
    BodyParserLimit parserLimit(kInputLimit);
    auto options = Options();
    ASSERT_EQ(options.payloadMaxLength, kInputLimit);
    options.maxBufferedPayloadSize = kInputLimit;
    const std::string body(kInputLimit, 'p');
    const std::string chunk = "100000\r\n" + std::string(1024 * 1024, 'p') + "\r\n";
    std::atomic<int> calls{0};
    dcp::HttpServer server(options, [&](GatewayHttpRequest request) {
        EXPECT_EQ(request.body, body);
        ++calls;
        return Reply("complete");
    });
    ASSERT_TRUE(server.Start(m_port));
    int expectedCalls = 0;
    for (const bool chunked : {false, true}) {
        SCOPED_TRACE(chunked);
        {
            RawHttpConnection rejected(m_port);
            if (chunked) {
                rejected.Send(ChunkedHeaders());
                for (int index = 0; index < 4; ++index) {
                    rejected.Send(chunk);
                }
                // 总正文已到 4 MiB；下一字节必须触发拒绝，无须等到最后的零长度块。
                rejected.Send("1\r\nx\r\n");
                EXPECT_EQ(rejected.ReadUntilClosed().find(" 200 "), std::string::npos);
            } else {
                rejected.Send(SubmitHeaders(kInputLimit + 1));
                EXPECT_NE(rejected.ReadResponse().find(" 413 "), std::string::npos);
            }
            EXPECT_EQ(calls.load(), expectedCalls);
        }
        RawHttpConnection accepted(m_port);
        if (chunked) {
            accepted.Send(ChunkedHeaders());
            for (int index = 0; index < 4; ++index) {
                accepted.Send(chunk);
            }
            EXPECT_EQ(calls.load(), expectedCalls);
            accepted.Send("0\r\n\r\n");
        } else {
            accepted.Send(SubmitHeaders(kInputLimit));
            accepted.Send(body);
        }
        const auto response = accepted.ReadResponse();
        EXPECT_NE(response.find(" 200 "), std::string::npos);
        EXPECT_NE(response.find("complete"), std::string::npos);
        EXPECT_EQ(calls.load(), ++expectedCalls);
    }
}

TEST_F(HttpServerTest, BrpcParserRejectsOversizeBodiesAndReturnsApplicationCapacity)
{
    auto options = Options();
    options.payloadMaxLength = 64;
    options.maxBufferedPayloadSize = 128;
    std::atomic<int> calls{0};
    dcp::HttpServer server(options, [&calls](GatewayHttpRequest request) {
        ++calls;
        return Reply(std::move(request.body));
    });
    ASSERT_TRUE(server.Start(m_port));
    {
        BodyParserLimit parserLimit(8);
        for (const bool chunked : {false, true}) {
            RawHttpConnection connection(m_port);
            if (chunked) {
                connection.Send(ChunkedHeaders() + "c\r\nabcdefghijkl\r\n0\r\n\r\n");
            } else {
                connection.Send(SubmitHeaders(12) + "abcdefghijkl");
            }
            const auto response = connection.ReadResponse();
            // 解析层拒绝可能直接关闭连接；不得把超限输入转交应用或返回接纳成功。
            EXPECT_TRUE(response.empty() || response.find(" 413 ") != std::string::npos) << response;
            EXPECT_EQ(calls.load(), 0);
        }
    }
    RawHttpConnection connection(m_port);
    connection.Send(SubmitHeaders(12) + "abcdefghijkl");
    const auto response = connection.ReadResponse();
    EXPECT_NE(response.find(" 200 "), std::string::npos);
    EXPECT_NE(response.find("abcdefghijkl"), std::string::npos);
    EXPECT_EQ(calls.load(), 1);
}

TEST_F(HttpServerTest, SharedBodyBudgetCoversHandlerTailAndBothLengthEncodings)
{
    auto options = Options();
    options.payloadMaxLength = 64;
    options.maxBufferedPayloadSize = 64;
    HandlerGate gate;
    std::atomic<int> calls{0};
    dcp::HttpServer server(options, [&](GatewayHttpRequest request) {
        if (++calls == 1) {
            gate.Wait();
        }
        return Reply(std::move(request.body));
    });
    ASSERT_TRUE(server.Start(m_port));
    auto first = std::async(std::launch::async, [port = m_port] {
        dcp::test::HttpClient client("127.0.0.1", port);
        return client.Request(
            brpc::HTTP_METHOD_POST, std::string(kSubmitPath), std::string(64, 'a'), "application/json"
        );
    });
    const bool entered = gate.WaitForEntry();
    EXPECT_TRUE(entered);
    try {
        if (entered) {
            {
                RawHttpConnection known(m_port);
                known.Send(SubmitHeaders(1));
                EXPECT_TRUE(known.HasIncomingData(1s));
                EXPECT_NE(known.ReadResponse().find(" 503 "), std::string::npos);
            }
            RawHttpConnection chunked(m_port);
            chunked.Send(ChunkedHeaders() + "1\r\nc\r\n0\r\n\r\n");
            const auto rejected = chunked.ReadUntilClosed();
            EXPECT_EQ(rejected.find(" 200 "), std::string::npos);
            EXPECT_EQ(calls.load(), 1);
            server.SetReady(true);
            dcp::test::HttpClient client("127.0.0.1", m_port);
            const auto metadata = client.Request(brpc::HTTP_METHOD_GET, "/api/dcp/v4/status");
            EXPECT_TRUE(metadata.response);
            if (metadata.response) {
                EXPECT_EQ(metadata.response->statusCode, 200);
            }
        }
    } catch (...) {
        gate.Release();
        first.wait();
        throw;
    }
    gate.Release();
    const auto completed = first.get();
    if (!completed.response.has_value()) {
        FAIL() << "completed.response 应包含完整 HTTP 响应";
    }
    EXPECT_EQ(completed.response->statusCode, 200);
    dcp::test::HttpClient client("127.0.0.1", m_port);
    const auto next = client.Request(brpc::HTTP_METHOD_POST, std::string(kSubmitPath), "d", "application/json");
    if (!next.response.has_value()) {
        FAIL() << "next.response 应包含完整 HTTP 响应";
    }
    EXPECT_EQ(next.response->statusCode, 200);
    EXPECT_EQ(calls.load(), 2);
}

TEST_F(HttpServerTest, ChunkedBodyBudgetChargesActualLengthInsteadOfRequestMaximum)
{
    auto options = Options();
    options.payloadMaxLength = 64;
    options.maxBufferedPayloadSize = 64;
    HandlerGate gate;
    std::atomic<int> calls{0};
    dcp::HttpServer server(options, [&](GatewayHttpRequest request) {
        if (++calls == 1) {
            gate.Wait();
        }
        return Reply(std::move(request.body));
    });
    ASSERT_TRUE(server.Start(m_port));
    auto first = std::async(std::launch::async, [port = m_port] {
        dcp::test::HttpClient client("127.0.0.1", port);
        return client.Request(
            brpc::HTTP_METHOD_POST, std::string(kSubmitPath), std::string(32, 'a'), "application/json"
        );
    });
    const bool entered = gate.WaitForEntry();
    EXPECT_TRUE(entered);
    try {
        if (entered) {
            RawHttpConnection chunked(m_port);
            chunked.Send(ChunkedHeaders() + "20\r\n" + std::string(32, 'b') + "\r\n0\r\n\r\n");
            const auto response = chunked.ReadResponse();
            EXPECT_NE(response.find(" 200 "), std::string::npos);
            EXPECT_NE(response.find(std::string(32, 'b')), std::string::npos);
        }
    } catch (...) {
        gate.Release();
        first.wait();
        throw;
    }
    gate.Release();
    const auto completed = first.get();
    if (!completed.response.has_value()) {
        FAIL() << "completed.response 应包含完整 HTTP 响应";
    }
    EXPECT_EQ(completed.response->statusCode, 200);
    dcp::test::HttpClient client("127.0.0.1", m_port);
    const auto next =
        client.Request(brpc::HTTP_METHOD_POST, std::string(kSubmitPath), std::string(64, 'c'), "application/json");
    if (!next.response.has_value()) {
        FAIL() << "next.response 应包含完整 HTTP 响应";
    }
    EXPECT_EQ(next.response->statusCode, 200);
    EXPECT_EQ(calls.load(), 3);
}

TEST(HttpErrorTest, FailureBodyHasOnlyIntegerCodeAndValidJsonMessage)
{
    const auto response =
        dcp::MakeHttpErrorResponse(500, dcp::HttpErrorCode::kExecutionFailed, std::string(1023, 'a') + "错误详情");
    EXPECT_EQ(response.status, 500);
    const auto error = nlohmann::json::parse(std::get<std::string>(response.body));
    EXPECT_EQ(error.size(), 2U);
    EXPECT_EQ(error.at("error_code"), 301);
    EXPECT_TRUE(error.at("error_code").is_number_integer());
    EXPECT_TRUE(error.at("error_message").is_string());
    EXPECT_EQ(error.at("error_message"), std::string(1023, 'a') + "错误详情");
    EXPECT_TRUE(response.headers.empty());
}

TEST(HttpErrorTest, MalformedMessageKeepsStatusAndPublicCode)
{
    const std::array<std::pair<std::string, std::string>, 5> messages{
        {{std::string("\xFF", 1), "�"},
         {std::string("\xC2", 1), "�"},
         {std::string("\xE4\xB8", 2), "�"},
         {std::string("\xF0\x9F\x92", 3), "�"},
         {std::string("错误") + std::string("\0\n\t", 3), std::string("错误") + std::string("\0\n\t", 3)}}
    };
    for (const auto& [message, expected] : messages) {
        const auto response = dcp::MakeHttpErrorResponse(503, dcp::HttpErrorCode::kUnavailable, message);
        EXPECT_EQ(response.status, 503);
        EXPECT_EQ(
            nlohmann::json::parse(std::get<std::string>(response.body)),
            (nlohmann::json{{"error_code", 201}, {"error_message", expected}})
        );
        EXPECT_TRUE(response.headers.empty());
    }
}

TEST(HttpErrorTest, JobMessageTruncatedWithinUtf8StillProducesOriginalError)
{
    dcp::JobTableOptions options;
    options.maxErrorMessageSize = 3;
    dcp::JobTable table(options);
    const dcp::JobTimePoint now{};
    auto prepared = dcp::test::MakeJobInvocation();
    prepared.deadline = now + 1s;
    ASSERT_TRUE(table.CreatePendingJob("truncated-message", prepared, now));
    const dcp::JobFailure failure{
        dcp::execution_contract::ExecutionFailure::Create(dcp::execution_contract::ExecutionCode::kUnavailable),
        "ab错误"
    };
    ASSERT_TRUE(table.CompleteJob("truncated-message", failure, now));
    const auto record = table.FindJob("truncated-message");
    if (!record) {
        FAIL() << "截断错误消息的 Job 记录缺失";
    }
    const auto* completed = record->Failure();
    if (!completed) {
        FAIL() << "Job 没有保留已提交的失败";
    }
    ASSERT_EQ(completed->message.size(), 3U);
    const auto response = dcp::MakeHttpErrorResponse(503, dcp::HttpErrorCode::kUnavailable, completed->message);
    EXPECT_EQ(response.status, 503);
    EXPECT_EQ(
        nlohmann::json::parse(std::get<std::string>(response.body)),
        (nlohmann::json{{"error_code", 201}, {"error_message", "ab�"}})
    );
}

TEST_F(HttpServerTest, HandlerFailureReleasesBodyBudgetAndAdmission)
{
    auto options = Options();
    options.maxConcurrency = 1;
    options.payloadMaxLength = 64;
    options.maxBufferedPayloadSize = 64;
    std::atomic<int> calls{0};
    dcp::HttpServer server(options, [&calls](GatewayHttpRequest request) {
        if (++calls == 1) {
            throw std::runtime_error("模拟业务适配失败");
        }
        return Reply(std::move(request.body));
    });
    ASSERT_TRUE(server.Start(m_port));
    dcp::test::HttpClient client("127.0.0.1", m_port);
    const auto failed =
        client.Request(brpc::HTTP_METHOD_POST, std::string(kSubmitPath), std::string(64, 'a'), "application/json");
    if (!failed.response.has_value()) {
        FAIL() << "failed.response 应包含完整 HTTP 响应";
    }
    EXPECT_EQ(failed.response->statusCode, 500);
    EXPECT_FALSE(nlohmann::json::parse(failed.response->body).contains("stage"));
    const auto next =
        client.Request(brpc::HTTP_METHOD_POST, std::string(kSubmitPath), std::string(64, 'b'), "application/json");
    if (!next.response.has_value()) {
        FAIL() << "next.response 应包含完整 HTTP 响应";
    }
    EXPECT_EQ(next.response->statusCode, 200);
    EXPECT_EQ(next.response->body, std::string(64, 'b'));
    EXPECT_EQ(calls.load(), 2);
}

TEST_F(HttpServerTest, TransferredInputReturnsBodyBudgetWhileSynchronousCallStillWaits)
{
    auto options = Options();
    options.maxConcurrency = 2;
    options.payloadMaxLength = 4;
    options.maxBufferedPayloadSize = 4;
    HandlerGate gate;
    std::atomic<int> calls{0};
    dcp::HttpServer server(options, [&](GatewayHttpRequest request) {
        auto ownedInput = std::move(request.body);
        request.inputTransferred();
        if (++calls == 1) {
            gate.Wait();
        }
        return Reply(std::move(ownedInput));
    });
    ASSERT_TRUE(server.Start(m_port));
    auto first = std::async(std::launch::async, [port = m_port] {
        dcp::test::HttpClient client("127.0.0.1", port);
        return client.Request(brpc::HTTP_METHOD_POST, std::string(kSubmitPath), "data", "application/json");
    });
    const bool entered = gate.WaitForEntry();
    EXPECT_TRUE(entered);
    if (entered) {
        EXPECT_EQ(first.wait_for(20ms), std::future_status::timeout);
        dcp::test::HttpClient client("127.0.0.1", m_port);
        const auto second =
            client.Request(brpc::HTTP_METHOD_POST, std::string(kSubmitPath), "next", "application/json");
        EXPECT_TRUE(second.response);
        if (second.response) {
            EXPECT_EQ(second.response->statusCode, 200);
            EXPECT_EQ(second.response->body, "next");
        }
    }
    gate.Release();
    const auto completed = first.get();
    if (!completed.response.has_value()) {
        FAIL() << "completed.response 应包含完整 HTTP 响应";
    }
    EXPECT_EQ(completed.response->body, "data");
    EXPECT_EQ(calls.load(), 2);
}

TEST_F(HttpServerTest, DisconnectedSynchronousWaitObservesStopAndReturnsAdmission)
{
    auto options = Options();
    options.maxConcurrency = 1;
    std::promise<void> entered;
    auto entry = entered.get_future();
    std::atomic<int> calls{0};
    std::atomic<bool> interrupted{false};
    dcp::HttpServer server(options, [&](GatewayHttpRequest request) {
        if (++calls == 1) {
            entered.set_value();
            interrupted = dcp::test::PollUntil([&request] { return request.stopRequested(); }, 2000, 5);
        }
        return Reply(std::move(request.body));
    });
    ASSERT_TRUE(server.Start(m_port));
    RawHttpConnection connection(m_port);
    connection.Send(SubmitHeaders(4) + "data");
    EXPECT_EQ(entry.wait_for(2s), std::future_status::ready);
    EXPECT_FALSE(connection.HasIncomingData(20ms));
    connection.Abort();
    EXPECT_TRUE(dcp::test::PollUntil([&interrupted] { return interrupted.load(); }, 2000, 5));
    dcp::test::HttpClient client("127.0.0.1", m_port);
    const auto next = client.Request(brpc::HTTP_METHOD_POST, std::string(kSubmitPath), "next", "application/json");
    if (!next.response.has_value()) {
        FAIL() << "next.response 应包含完整 HTTP 响应";
    }
    EXPECT_EQ(next.response->statusCode, 200);
    EXPECT_EQ(next.response->body, "next");
}

TEST_F(HttpServerTest, StopWakesSynchronousWaitAndJoinDrainsWithoutClientAbort)
{
    std::promise<void> entered;
    auto entry = entered.get_future();
    std::atomic<bool> interrupted{false};
    dcp::HttpServer server(Options(), [&](GatewayHttpRequest request) {
        entered.set_value();
        interrupted = dcp::test::PollUntil([&request] { return request.stopRequested(); }, 2000, 5);
        return Reply(std::move(request.body));
    });
    ASSERT_TRUE(server.Start(m_port));
    RawHttpConnection connection(m_port);
    connection.Send(SubmitHeaders(4) + "data");
    EXPECT_EQ(entry.wait_for(2s), std::future_status::ready);
    auto stopped = std::async(std::launch::async, [&server] {
        server.Stop();
        server.Join();
    });
    EXPECT_EQ(stopped.wait_for(2s), std::future_status::ready);
    EXPECT_EQ(connection.ReadUntilClosed().find(" 200 "), std::string::npos);
    stopped.get();
    EXPECT_TRUE(interrupted.load());
}

TEST_F(HttpServerTest, ActiveSynchronousCallCanWaitBeyondConnectionIdleTimeout)
{
    auto options = Options();
    options.idleTimeout = 1s;
    dcp::HttpServer server(options, [](GatewayHttpRequest request) {
        std::this_thread::sleep_for(1200ms);
        return Reply(std::move(request.body));
    });
    ASSERT_TRUE(server.Start(m_port));
    dcp::test::HttpClient client("127.0.0.1", m_port);
    const auto result = client.Request(brpc::HTTP_METHOD_POST, std::string(kSubmitPath), "data", "application/json");
    if (!result.response.has_value()) {
        FAIL() << result.transportError;
    }
    EXPECT_EQ(result.response->statusCode, 200);
    EXPECT_EQ(result.response->body, "data");
}

TEST_F(HttpServerTest, NonSubmitChunkedBodyMustBeActuallyEmpty)
{
    std::atomic<int> calls{0};
    dcp::HttpServer server(Options(), [&calls](GatewayHttpRequest request) {
        ++calls;
        EXPECT_TRUE(request.body.empty());
        return Reply("accepted");
    });
    ASSERT_TRUE(server.Start(m_port));
    const std::string headers =
        "GET /api/dcp/v4/metrics HTTP/1.1\r\nHost: localhost\r\n"
        "Transfer-Encoding: chunked\r\nConnection: close\r\n\r\n";
    {
        RawHttpConnection connection(m_port);
        connection.Send(headers + "0\r\n\r\n");
        EXPECT_NE(connection.ReadResponse().find(" 200 "), std::string::npos);
    }
    {
        RawHttpConnection connection(m_port);
        connection.Send(headers + "1\r\nx\r\n0\r\n\r\n");
        const auto rejected = connection.ReadUntilClosed();
        EXPECT_EQ(rejected.find(" 200 "), std::string::npos);
    }
    EXPECT_EQ(calls.load(), 1);
}

TEST_F(HttpServerTest, SaturatedDiscoveryAdmissionKeepsMetricsAndProbeAvailable)
{
    auto options = Options();
    options.maxConcurrency = 1;
    HandlerGate gate;
    dcp::HttpServer server(options, [&gate](GatewayHttpRequest request) {
        if (request.route.action == dcp::HttpAction::kListPlugins) {
            gate.Wait();
        }
        return Reply("ok");
    });
    server.SetReady(true);
    ASSERT_TRUE(server.Start(m_port));
    auto first = std::async(std::launch::async, [port = m_port] {
        dcp::test::HttpClient client("127.0.0.1", port);
        return client.Request(brpc::HTTP_METHOD_GET, "/api/dcp/v4/plugins");
    });
    const bool entered = gate.WaitForEntry();
    EXPECT_TRUE(entered);
    try {
        if (entered) {
            dcp::test::HttpClient client("127.0.0.1", m_port);
            const auto rejected = client.Request(brpc::HTTP_METHOD_GET, "/api/dcp/v4/plugins");
            EXPECT_TRUE(rejected.response);
            if (rejected.response) {
                EXPECT_EQ(rejected.response->statusCode, 503);
            }
            for (const auto* path : {"/api/dcp/v4/metrics", "/api/dcp/v4/status"}) {
                const auto metadata = client.Request(brpc::HTTP_METHOD_GET, path);
                EXPECT_TRUE(metadata.response);
                if (metadata.response) {
                    EXPECT_EQ(metadata.response->statusCode, 200);
                }
            }
        }
    } catch (...) {
        gate.Release();
        first.wait();
        throw;
    }
    gate.Release();
    const auto completed = first.get();
    if (!completed.response.has_value()) {
        FAIL() << "completed.response 应包含完整 HTTP 响应";
    }
    EXPECT_EQ(completed.response->statusCode, 200);
}

TEST_F(HttpServerTest, IncompleteUploadConsumesAdmissionAndKeepsOtherGroupsAvailable)
{
    auto options = Options();
    options.maxConcurrency = 1;
    options.payloadMaxLength = 4;
    options.maxBufferedPayloadSize = 4;
    std::atomic<int> calls{0};
    dcp::HttpServer server(options, [&calls](GatewayHttpRequest request) {
        ++calls;
        return Reply(std::move(request.body));
    });
    ASSERT_TRUE(server.Start(m_port));
    RawHttpConnection connection(m_port);
    connection.Send(SubmitHeaders(4) + "ab");
    EXPECT_FALSE(connection.HasIncomingData(100ms));
    EXPECT_EQ(calls.load(), 0);
    dcp::test::HttpClient client("127.0.0.1", m_port);
    const auto other = client.Request(brpc::HTTP_METHOD_POST, std::string(kSubmitPath), "done", "application/json");
    if (!other.response.has_value()) {
        FAIL() << "other.response 应包含完整 HTTP 响应";
    }
    EXPECT_EQ(other.response->statusCode, 503);
    EXPECT_EQ(calls.load(), 0);
    server.SetReady(true);
    for (const auto* path :
         {"/api/dcp/v4/plugins", "/api/dcp/v4/plugins/test.input", "/api/dcp/v4/metrics", "/api/dcp/v4/status"}) {
        SCOPED_TRACE(path);
        const auto available = client.Request(brpc::HTTP_METHOD_GET, path);
        if (!available.response.has_value()) {
            FAIL() << available.transportError;
        }
        EXPECT_EQ(available.response->statusCode, 200);
    }
    const auto unrelatedCalls = calls.load();
    connection.Send("cd");
    const auto response = connection.ReadResponse();
    EXPECT_NE(response.find(" 200 "), std::string::npos);
    EXPECT_NE(response.find("abcd"), std::string::npos);
    EXPECT_EQ(calls.load(), unrelatedCalls + 1);
    const auto next = client.Request(brpc::HTTP_METHOD_POST, std::string(kSubmitPath), "done", "application/json");
    if (!next.response.has_value()) {
        FAIL() << next.transportError;
    }
    EXPECT_EQ(next.response->statusCode, 200);
    EXPECT_EQ(calls.load(), unrelatedCalls + 2);
}

TEST_F(HttpServerTest, IncompleteKnownLengthReservesDeclaredBudgetBeforeBodyArrives)
{
    BodyParserLimit parserLimit(4U * 1024 * 1024);
    auto options = Options();
    options.maxConcurrency = 2;
    options.payloadMaxLength = 4;
    options.maxBufferedPayloadSize = 4;
    std::atomic<int> calls{0};
    dcp::HttpServer server(options, [&calls](GatewayHttpRequest request) {
        ++calls;
        return Reply(std::move(request.body));
    });
    ASSERT_TRUE(server.Start(m_port));
    RawHttpConnection first(m_port);
    first.Send(SubmitHeaders(4));
    EXPECT_FALSE(first.HasIncomingData(100ms));
    EXPECT_EQ(calls.load(), 0);
    {
        RawHttpConnection rejected(m_port);
        rejected.Send(SubmitHeaders(1));
        ASSERT_TRUE(rejected.HasIncomingData(1s));
        EXPECT_NE(rejected.ReadResponse().find(" 503 "), std::string::npos);
        EXPECT_EQ(calls.load(), 0);
    }
    first.Send("data");
    EXPECT_NE(first.ReadResponse().find(" 200 "), std::string::npos);
    dcp::test::HttpClient client("127.0.0.1", m_port);
    const auto next = client.Request(brpc::HTTP_METHOD_POST, std::string(kSubmitPath), "more", "application/json");
    if (!next.response.has_value()) {
        FAIL() << next.transportError;
    }
    EXPECT_EQ(next.response->statusCode, 200);
    EXPECT_EQ(calls.load(), 2);
}

TEST_F(HttpServerTest, ReceiveDeadlineIsAbsoluteAndReleasesAdmissionAndBudget)
{
    BodyParserLimit parserLimit(4U * 1024 * 1024);
    auto options = Options();
    options.maxConcurrency = 1;
    options.payloadMaxLength = 4;
    options.maxBufferedPayloadSize = 4;
    options.receiveTimeout = 180ms;
    std::atomic<int> calls{0};
    dcp::HttpServer server(options, [&calls](GatewayHttpRequest request) {
        ++calls;
        return Reply(std::move(request.body));
    });
    ASSERT_TRUE(server.Start(m_port));
    for (const bool chunked : {false, true}) {
        SCOPED_TRACE(chunked);
        RawHttpConnection connection(m_port);
        connection.Send(chunked ? ChunkedHeaders() : SubmitHeaders(4));
        EXPECT_FALSE(connection.HasIncomingData(60ms));
        connection.Send(chunked ? "1\r\na\r\n" : "a");
        EXPECT_FALSE(connection.HasIncomingData(60ms));
        connection.Send(chunked ? "1\r\nb\r\n" : "b");
        ASSERT_TRUE(connection.HasIncomingData(120ms));
        const auto failed = connection.ReadUntilClosed();
        EXPECT_EQ(failed.find(" 200 "), std::string::npos);
        EXPECT_EQ(calls.load(), chunked ? 1 : 0);
        dcp::test::HttpClient client("127.0.0.1", m_port);
        const auto next = client.Request(brpc::HTTP_METHOD_POST, std::string(kSubmitPath), "done", "application/json");
        if (!next.response.has_value()) {
            FAIL() << next.transportError;
        }
        EXPECT_EQ(next.response->statusCode, 200);
        EXPECT_EQ(next.response->body, "done");
    }
    EXPECT_EQ(calls.load(), 2);
}

TEST_F(HttpServerTest, LastBodyPartCompetesWithReceiveDeadlineAndReturnsCapacity)
{
    auto options = Options();
    options.maxConcurrency = 1;
    options.payloadMaxLength = 4;
    options.maxBufferedPayloadSize = 4;
    options.receiveTimeout = 80ms;
    std::atomic<int> calls{0};
    dcp::HttpServer server(options, [&calls](GatewayHttpRequest request) {
        ++calls;
        EXPECT_EQ(request.body, "abcd");
        return Reply(std::move(request.body));
    });
    ASSERT_TRUE(server.Start(m_port));
    const int defaultReceiveBuffer = 0;
    const auto socketTimeout = 1s;
    RawHttpConnection connection(m_port, defaultReceiveBuffer, socketTimeout);
    const auto headersSentAt = std::chrono::steady_clock::now();
    const auto lastPartTime = headersSentAt + options.receiveTimeout;
    connection.Send(SubmitHeaders(4) + "ab");
    std::promise<std::chrono::steady_clock::time_point> sendAttempt;
    auto attempted = sendAttempt.get_future();
    auto sender = std::async(std::launch::async, [&connection, &sendAttempt, lastPartTime] {
        std::this_thread::sleep_until(lastPartTime);
        sendAttempt.set_value(std::chrono::steady_clock::now());
        try {
            connection.Send("cd");
            return true;
        } catch (const std::runtime_error&) {
            // 截止先获胜时 socket 已结束，发送失败也是竞争的合法结果。
            return false;
        }
    });
    EXPECT_FALSE(connection.HasIncomingData(40ms));
    EXPECT_EQ(calls.load(), 0);
    // 本地原始 socket 收发均限时一秒；异常路径由 future 析构等待有界发送，再关闭连接。
    const auto response = connection.ReadResponse();
    EXPECT_EQ(attempted.wait_for(500ms), std::future_status::ready);
    EXPECT_GE(attempted.get(), lastPartTime);
    const auto senderStatus = sender.wait_for(2s);
    EXPECT_EQ(senderStatus, std::future_status::ready);
    if (senderStatus != std::future_status::ready) {
        // 不修改 fd 成员，shutdown 可以安全打断仍在另一个线程中的 send。
        connection.EndInput();
    }
    const bool lastPartSent = sender.get();
    int accepted = 0;
    if (response.empty()) {
        // ReadResponse 只有真实 EOF/ECONNRESET 才返回空值，不能以读取超时代表截止成功。
        EXPECT_EQ(calls.load(), 0);
    } else {
        ASSERT_NE(response.find(" 200 "), std::string::npos) << response;
        const auto headerEnd = response.find("\r\n\r\n");
        ASSERT_NE(headerEnd, std::string::npos);
        EXPECT_EQ(response.substr(headerEnd + 4), "abcd");
        EXPECT_TRUE(lastPartSent);
        EXPECT_EQ(calls.load(), 1);
        accepted = 1;
    }
    dcp::test::HttpClient client("127.0.0.1", m_port);
    const auto next = client.Request(brpc::HTTP_METHOD_POST, std::string(kSubmitPath), "abcd", "application/json");
    if (!next.response.has_value()) {
        FAIL() << next.transportError;
    }
    EXPECT_EQ(next.response->statusCode, 200);
    EXPECT_EQ(next.response->body, "abcd");
    EXPECT_EQ(calls.load(), accepted + 1);
}

TEST_F(HttpServerTest, StopCancelsIncompleteUploadAndDrainsWithoutClientAbort)
{
    std::atomic<int> calls{0};
    dcp::HttpServer server(Options(), [&calls](GatewayHttpRequest request) {
        ++calls;
        return Reply(std::move(request.body));
    });
    ASSERT_TRUE(server.Start(m_port));
    RawHttpConnection connection(m_port);
    connection.Send(SubmitHeaders(4) + "ab");
    EXPECT_FALSE(connection.HasIncomingData(100ms));
    std::promise<void> stoppedReceiving;
    auto stopIssued = stoppedReceiving.get_future();
    auto stopped = std::async(std::launch::async, [&server, &stoppedReceiving] {
        server.Stop();
        stoppedReceiving.set_value();
        server.Join();
    });
    EXPECT_EQ(stopIssued.wait_for(2s), std::future_status::ready);
    const auto status = stopped.wait_for(2s);
    EXPECT_EQ(status, std::future_status::ready);
    if (status != std::future_status::ready) {
        // 已报告排空失败后才关闭客户端，确保失败测试自身不永久等待。
        connection.Abort();
    } else {
        const auto rejected = connection.ReadUntilClosed();
        EXPECT_EQ(rejected.find(" 200 "), std::string::npos);
    }
    stopped.get();
    EXPECT_EQ(calls.load(), 0);
}

TEST_F(HttpServerTest, JoinRetainsAcceptedHandlerUntilItsBodyTailCompletes)
{
    auto options = Options();
    options.maxConcurrency = 1;
    options.payloadMaxLength = 4;
    options.maxBufferedPayloadSize = 4;
    HandlerGate gate;
    std::atomic<int> calls{0};
    dcp::HttpServer server(options, [&](GatewayHttpRequest request) {
        ++calls;
        gate.Wait();
        EXPECT_EQ(request.body, "data");
        return Reply(std::move(request.body));
    });
    ASSERT_TRUE(server.Start(m_port));
    auto request = std::async(std::launch::async, [port = m_port] {
        dcp::test::HttpClient client("127.0.0.1", port);
        return client.Request(brpc::HTTP_METHOD_POST, std::string(kSubmitPath), "data", "application/json");
    });
    const auto entered = gate.WaitForEntry();
    EXPECT_TRUE(entered);
    if (!entered) {
        gate.Release();
        request.wait();
        return;
    }
    std::promise<void> stoppedReceiving;
    auto stopIssued = stoppedReceiving.get_future();
    auto stopped = std::async(std::launch::async, [&server, &stoppedReceiving] {
        server.Stop();
        stoppedReceiving.set_value();
        server.Join();
    });
    EXPECT_EQ(stopIssued.wait_for(2s), std::future_status::ready);
    // 已进入业务回调的拥有型正文和被借用处理器必须存活至回调返回。
    EXPECT_EQ(stopped.wait_for(100ms), std::future_status::timeout);
    EXPECT_EQ(calls.load(), 1);
    gate.Release();
    const auto completed = request.get();
    EXPECT_TRUE(!completed.response || completed.response->statusCode != 200);
    EXPECT_EQ(stopped.wait_for(2s), std::future_status::ready);
    stopped.get();
    EXPECT_EQ(calls.load(), 1);
}

TEST_F(HttpServerTest, TruncatedBodyNeverBecomesSuccessfulInput)
{
    auto options = Options();
    options.payloadMaxLength = 8;
    options.maxBufferedPayloadSize = 8;
    std::atomic<int> calls{0};
    dcp::HttpServer server(options, [&calls](GatewayHttpRequest request) {
        ++calls;
        return Reply(std::move(request.body));
    });
    ASSERT_TRUE(server.Start(m_port));
    RawHttpConnection connection(m_port);
    connection.Send(SubmitHeaders(8) + "ab");
    connection.EndInput();
    const auto response = connection.ReadUntilClosed();
    EXPECT_EQ(response.find(" 200 "), std::string::npos);
    EXPECT_EQ(calls.load(), 0);
    dcp::test::HttpClient client("127.0.0.1", m_port);
    const auto next = client.Request(brpc::HTTP_METHOD_POST, std::string(kSubmitPath), "complete", "application/json");
    if (!next.response.has_value()) {
        FAIL() << "next.response 应包含完整 HTTP 响应";
    }
    EXPECT_EQ(next.response->statusCode, 200);
    EXPECT_EQ(next.response->body, "complete");
    server.Stop();
    server.Join();
    EXPECT_EQ(calls.load(), 1);
}

TEST_F(HttpServerTest, OwnedBodySurvivesHttpInputTransfer)
{
    auto options = Options();

    std::optional<GatewayHttpRequest> retained;
    dcp::HttpServer server(options, [&](GatewayHttpRequest request) {
        retained.emplace(std::move(request));
        retained->inputTransferred();
        retained->inputTransferred = {};
        retained->stopRequested = {};
        return Reply("ok");
    });
    ASSERT_TRUE(server.Start(m_port));
    dcp::test::HttpClient client("127.0.0.1", m_port);
    const auto result = client.Request(
        brpc::HTTP_METHOD_POST, std::string(kSubmitPath), std::string(1000, 'x'), "application/octet-stream"
    );
    if (!result.response.has_value()) {
        FAIL() << result.transportError;
    }
    EXPECT_EQ(result.response->statusCode, 200);
    server.Stop();
    server.Join();
    if (!retained) {
        FAIL() << "处理回调未保留接收请求";
    }
    EXPECT_EQ(retained->body, std::string(1000, 'x'));
    retained.reset();
}

TEST_F(HttpServerTest, UnsupportedCompressionIsRejectedBeforeBody)
{
    std::atomic<int> calls{0};
    dcp::HttpServer server(Options(), [&calls](GatewayHttpRequest request) {
        ++calls;
        return Reply(std::move(request.body));
    });
    ASSERT_TRUE(server.Start(m_port));
    RawHttpConnection connection(m_port);
    connection.Send(
        "POST " + std::string(kSubmitPath) +
        " HTTP/1.1\r\nHost: localhost\r\nContent-Type: application/json\r\nContent-Encoding: gzip\r\n"
        "Content-Length: 4\r\nConnection: keep-alive\r\n\r\n"
    );
    ASSERT_TRUE(connection.HasIncomingData(1s));
    const auto response = connection.ReadResponse();
    EXPECT_NE(response.find(" 415 "), std::string::npos);
    const auto headerEnd = response.find("\r\n\r\n");
    ASSERT_NE(headerEnd, std::string::npos);
    auto headers = response.substr(0, headerEnd + 2);
    std::transform(headers.begin(), headers.end(), headers.begin(), [](unsigned char value) {
        return static_cast<char>(std::tolower(value));
    });
    EXPECT_NE(headers.find("\r\nconnection: close\r\n"), std::string::npos) << response;
    EXPECT_EQ(calls.load(), 0);
}

TEST_F(HttpServerTest, ChunkedResponsePreservesTheOriginalResultBeforeWindowCopy)
{
    const std::string body(256 * 1024, 'r');
    auto options = Options();

    std::atomic<bool> unchangedAddress{false};
    dcp::HttpServer server(options, [&](GatewayHttpRequest) {
        std::string bytes(body);
        const auto* original = bytes.data();
        auto response = ResultReply(std::move(bytes));
        unchangedAddress = std::get<dcp::JobResult>(response.body).MemoryBytes().data() == original;
        return response;
    });
    ASSERT_TRUE(server.Start(m_port));
    dcp::test::HttpClient client("127.0.0.1", m_port);
    const auto result = client.Request(brpc::HTTP_METHOD_POST, std::string(kSubmitPath), "", "application/json");
    if (!result.response) {
        FAIL() << "未收到完整 HTTP 响应：" << result.transportError;
    }
    EXPECT_EQ(result.response->statusCode, 200);
    EXPECT_EQ(result.response->body, body);
    EXPECT_EQ(result.response->HeaderValue("Transfer-Encoding"), "chunked");
    EXPECT_TRUE(result.response->HeaderValue("Content-Length").empty());
    EXPECT_TRUE(unchangedAddress.load());
    server.Stop();
    server.Join();
}

TEST_F(HttpServerTest, EmptyOwnedResultReturnsZeroLength)
{
    auto options = Options();

    dcp::HttpServer server(options, [&](GatewayHttpRequest) { return ResultReply({}); });
    ASSERT_TRUE(server.Start(m_port));
    dcp::test::HttpClient client("127.0.0.1", m_port);
    const auto result = client.Request(brpc::HTTP_METHOD_POST, std::string(kSubmitPath), "", "application/json");
    if (!result.response) {
        FAIL() << "未收到完整 HTTP 响应：" << result.transportError;
    }
    EXPECT_EQ(result.response->statusCode, 200);
    EXPECT_TRUE(result.response->body.empty());
    EXPECT_TRUE(result.response->HeaderValue("Content-Length").empty());
    EXPECT_EQ(result.response->HeaderValue("Transfer-Encoding"), "chunked");
    server.Stop();
    server.Join();
}

TEST_F(HttpServerTest, SlowUploadLocalInputLimitDoesNotBlockAnAlreadyOwnedNormalResult)
{
    const std::string body(64, 'r');
    auto options = Options();
    options.payloadMaxLength = body.size();
    options.maxBufferedPayloadSize = body.size();

    // 先持有完整结果，随后慢上传占满 HTTP 局部输入容量。
    auto ownedResult = ResultReply(body);

    dcp::HttpServer server(options, [&](GatewayHttpRequest request) {
        request.inputTransferred();
        return std::move(ownedResult);
    });
    ASSERT_TRUE(server.Start(m_port));
    RawHttpConnection slow(m_port);
    slow.Send(SubmitHeaders(body.size()));
    EXPECT_FALSE(slow.HasIncomingData(20ms));

    dcp::test::HttpClient client("127.0.0.1", m_port);
    const auto result = client.Request(brpc::HTTP_METHOD_POST, std::string(kSubmitPath), "", "application/json");
    if (!result.response) {
        FAIL() << "未收到完整 HTTP 响应：" << result.transportError;
    }
    EXPECT_EQ(result.response->statusCode, 200);
    EXPECT_EQ(result.response->body, body);
    EXPECT_TRUE(result.response->HeaderValue("Content-Length").empty());
    EXPECT_EQ(result.response->HeaderValue("Transfer-Encoding"), "chunked");
    slow.Abort();
    server.Stop();
    server.Join();
}

TEST_F(HttpServerTest, StopRetainsBackpressuredResponseUntilSocketActuallyDrains)
{
    SocketWriteLimits writeLimits;
    const std::string body(5 * 1024 * 1024, 'r');
    auto options = Options();
    options.maxConcurrency = 1;

    dcp::HttpServer server(options, [&](GatewayHttpRequest) { return ResultReply(body); });
    ASSERT_TRUE(server.Start(m_port));
    RawHttpConnection connection(m_port, 4096);
    connection.Send(SubmitHeaders(0));
    ASSERT_TRUE(connection.HasIncomingData(1s));
    // socket 队列仍借用发送块；结果与入口许可必须保留到发送尾部。
    dcp::test::HttpClient client("127.0.0.1", m_port);
    const auto blocked = client.Request(brpc::HTTP_METHOD_POST, std::string(kSubmitPath), "", "application/json");
    if (!blocked.response) {
        FAIL() << "未收到完整 HTTP 响应：" << blocked.transportError;
    }
    EXPECT_EQ(blocked.response->statusCode, 503);
    auto stopped = std::async(std::launch::async, [&server] {
        server.Stop();
        server.Join();
    });
    const auto status = stopped.wait_for(2s);
    EXPECT_EQ(status, std::future_status::ready);
    // 仅在已报告停止失败后断连，避免失败测试永久阻塞。
    if (status != std::future_status::ready) {
        connection.Abort();
    }
    stopped.get();
    EXPECT_EQ(server.SendSnapshot().bufferedBytes, 0U);
}

TEST_F(HttpServerTest, DisconnectedChunkedResponseReturnsMemoryAndAdmissionWithoutStop)
{
    SocketWriteLimits writeLimits;
    const std::string body(4 * 1024 * 1024, 'r');
    auto options = Options();
    options.maxConcurrency = 1;

    dcp::HttpServer server(options, [&](GatewayHttpRequest request) {
        if (request.body == "probe") {
            return Reply("");
        }
        return ResultReply(body);
    });
    ASSERT_TRUE(server.Start(m_port));
    RawHttpConnection connection(m_port, 4096);
    connection.Send(SubmitHeaders(0));
    ASSERT_TRUE(connection.HasIncomingData(1s));
    connection.Abort();
    dcp::test::HttpClient client("127.0.0.1", m_port);
    // 用夹具的空响应探测计算组许可，避免在轮询中启动大结果发送。
    ASSERT_TRUE(dcp::test::PollUntil(
        [&] {
            const auto probe =
                client.Request(brpc::HTTP_METHOD_POST, std::string(kSubmitPath), "probe", "application/json");
            return probe.response && probe.response->statusCode == 200;
        },
        2000
    ));
    const auto next = client.Request(brpc::HTTP_METHOD_POST, std::string(kSubmitPath), "", "application/json");
    if (!next.response) {
        FAIL() << "未收到完整 HTTP 响应：" << next.transportError;
    }
    EXPECT_EQ(next.response->statusCode, 200);
    EXPECT_EQ(next.response->body, body);
    server.Stop();
    server.Join();
}

TEST_F(HttpServerTest, OrdinaryResponseRetainsMemoryAndAdmissionUntilSocketDrains)
{
    SocketWriteLimits writeLimits;
    const std::string body(5 * 1024 * 1024, 'r');
    auto options = Options();
    options.maxConcurrency = 1;

    dcp::HttpServer server(options, [&](GatewayHttpRequest) { return Reply(body); });
    ASSERT_TRUE(server.Start(m_port));
    RawHttpConnection connection(m_port, 4096);
    connection.Send("GET /api/dcp/v4/plugins HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n");
    ASSERT_TRUE(connection.HasIncomingData(1s));
    // socket 队列仍借用发送块；结果与入口许可必须保留到发送尾部。
    dcp::test::HttpClient client("127.0.0.1", m_port);
    const auto blocked = client.Request(brpc::HTTP_METHOD_GET, "/api/dcp/v4/plugins");
    if (!blocked.response) {
        FAIL() << "未收到完整 HTTP 响应：" << blocked.transportError;
    }
    EXPECT_EQ(blocked.response->statusCode, 503);
    auto stopped = std::async(std::launch::async, [&server] {
        server.Stop();
        server.Join();
    });
    EXPECT_EQ(stopped.wait_for(100ms), std::future_status::timeout);
    connection.Abort();
    EXPECT_EQ(stopped.wait_for(2s), std::future_status::ready);
    stopped.get();
}

TEST_F(HttpServerTest, OrdinaryResponseDisconnectReturnsMemoryAndAdmission)
{
    SocketWriteLimits writeLimits;
    const std::string body(4 * 1024 * 1024, 'r');
    auto options = Options();
    options.maxConcurrency = 1;

    dcp::HttpServer server(options, [&](GatewayHttpRequest request) {
        if (request.route.action == dcp::HttpAction::kDescribePlugin) {
            return Reply("");
        }
        return Reply(body);
    });
    ASSERT_TRUE(server.Start(m_port));
    RawHttpConnection connection(m_port, 4096);
    connection.Send("GET /api/dcp/v4/plugins HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n");
    ASSERT_TRUE(connection.HasIncomingData(1s));
    connection.Abort();
    dcp::test::HttpClient client("127.0.0.1", m_port);
    // Abort 先发断连事实，许可仍等真实 IOBuf 尾部；只轮询安全的空元数据响应，不重提计算。
    ASSERT_TRUE(dcp::test::PollUntil(
        [&] {
            const auto probe = client.Request(brpc::HTTP_METHOD_GET, "/api/dcp/v4/plugins/test.input");
            return probe.response && probe.response->statusCode == 200;
        },
        2000
    ));
    const auto next = client.Request(brpc::HTTP_METHOD_GET, "/api/dcp/v4/plugins");
    if (!next.response) {
        FAIL() << "未收到完整 HTTP 响应：" << next.transportError;
    }
    EXPECT_EQ(next.response->statusCode, 200);
    EXPECT_EQ(next.response->body, body);
    server.Stop();
    server.Join();
}

TEST_F(HttpServerTest, HeadCannotInvokeAndColdResultUsesBoundedSending)
{
    const std::string body(128 * 1024, 'r');
    dcp::storage::FileStore store(ResultOptions());
    ASSERT_FALSE(store.Reserve("result", body.size()));
    auto write = store.BeginWrite("result", body.size());
    ASSERT_TRUE(std::holds_alternative<dcp::storage::FileWriter>(write));
    auto writer = std::get<dcp::storage::FileWriter>(std::move(write));
    for (std::size_t offset = 0; offset < body.size(); offset += 64 * 1024) {
        ASSERT_FALSE(writer.Write(std::string_view(body).substr(offset, 64 * 1024)));
    }
    ASSERT_TRUE(std::holds_alternative<dcp::storage::FilePublication>(writer.Commit()));
    std::atomic<int> calls{0};
    dcp::HttpServer server(Options(), [&](GatewayHttpRequest) {
        ++calls;
        auto read = writer.TakeFile();
        if (std::holds_alternative<dcp::storage::FileFailure>(read)) {
            throw std::runtime_error("测试文件结果租约获取失败");
        }
        GatewayHttpResponse response;
        response.contentType = "application/octet-stream";
        response.body = dcp::JobResult(dcp::payload::Payload(std::get<dcp::storage::FileLease>(std::move(read))));
        response.invocation = dcp::HttpInvocationContext{"diagnostic-job", "diagnostic-request"};
        return response;
    });
    ASSERT_TRUE(server.Start(m_port));
    dcp::test::HttpClient client("127.0.0.1", m_port);
    const auto head = client.Request(brpc::HTTP_METHOD_HEAD, std::string(kSubmitPath));
    if (!head.response) {
        FAIL() << "未收到完整 HTTP 响应：" << head.transportError;
    }
    EXPECT_EQ(head.response->statusCode, 405);
    EXPECT_TRUE(head.response->body.empty());
    EXPECT_EQ(calls.load(), 0);
    const auto rejected = client.Request(brpc::HTTP_METHOD_POST, std::string(kSubmitPath), "", "application/json");
    if (!rejected.response) {
        FAIL() << "未收到完整 HTTP 响应：" << rejected.transportError;
    }
    EXPECT_EQ(rejected.response->statusCode, 200);
    EXPECT_EQ(rejected.response->HeaderValue("Content-Type"), "application/octet-stream");
    EXPECT_TRUE(rejected.response->HeaderValue("Content-Length").empty());
    EXPECT_EQ(rejected.response->HeaderValue("Transfer-Encoding"), "chunked");
    EXPECT_EQ(rejected.response->body, body);
    EXPECT_TRUE(rejected.response->HeaderValue("DCP-Job-Id").empty());
    EXPECT_TRUE(rejected.response->HeaderValue("DCP-Request-Id").empty());
    EXPECT_EQ(calls.load(), 1);
    server.Stop();
    server.Join();
    EXPECT_EQ(store.Snapshot().readFailures, 0U);
    EXPECT_EQ(store.Snapshot().activeReaders, 0U);
}

TEST_F(HttpServerTest, HandlerFailureReturnsOwnedResultMemoryAndAdmission)
{
    auto options = Options();
    options.maxConcurrency = 1;

    std::atomic<int> calls{0};
    dcp::HttpServer server(options, [&](GatewayHttpRequest) {
        auto response = ResultReply(std::string(512, 'r'));
        if (++calls == 1) {
            throw std::runtime_error("模拟结果交付前处理异常");
        }
        return response;
    });
    ASSERT_TRUE(server.Start(m_port));
    dcp::test::HttpClient client("127.0.0.1", m_port);
    const auto failed = client.Request(brpc::HTTP_METHOD_POST, std::string(kSubmitPath), "", "application/json");
    if (!failed.response) {
        FAIL() << "未收到完整 HTTP 响应：" << failed.transportError;
    }
    EXPECT_EQ(failed.response->statusCode, 500);
    EXPECT_FALSE(nlohmann::json::parse(failed.response->body).contains("stage"));
    const auto next = client.Request(brpc::HTTP_METHOD_POST, std::string(kSubmitPath), "", "application/json");
    if (!next.response) {
        FAIL() << "未收到完整 HTTP 响应：" << next.transportError;
    }
    EXPECT_EQ(next.response->statusCode, 200);
    EXPECT_EQ(next.response->body, std::string(512, 'r'));
    server.Stop();
    server.Join();
}

TEST_F(HttpServerTest, StopBeforeResultHandoffDiscardsOwnedMemoryAndDrains)
{
    auto options = Options();

    std::promise<void> entered;
    auto entry = entered.get_future();
    std::atomic<bool> interrupted{false};
    dcp::HttpServer server(options, [&](GatewayHttpRequest request) {
        auto response = ResultReply(std::string(512, 'r'));
        entered.set_value();
        interrupted = dcp::test::PollUntil([&request] { return request.stopRequested(); }, 2000, 5);
        return response;
    });
    ASSERT_TRUE(server.Start(m_port));
    RawHttpConnection connection(m_port);
    connection.Send(SubmitHeaders(0));
    EXPECT_EQ(entry.wait_for(2s), std::future_status::ready);
    server.Stop();
    server.Join();
    EXPECT_TRUE(interrupted.load());
    EXPECT_EQ(connection.ReadUntilClosed().find(" 200 "), std::string::npos);
}
}  // namespace
