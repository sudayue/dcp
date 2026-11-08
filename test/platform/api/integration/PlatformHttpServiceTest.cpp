/** @brief 正式 control、execution 和统一插件宿主的二进制 HTTP v4 纵向合同。 */
#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <poll.h>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <arpa/inet.h>
#include <butil/memory/scope_guard.h>
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include <spdlog/sinks/base_sink.h>
#include <spdlog/spdlog.h>
#include <sys/socket.h>
#include <unistd.h>

#include "HttpClient.h"
#include "application/PlatformApp.h"
#include "contracts/PluginRegistration.h"
#include "infra/identity/Uuid.h"
#include "plugins/framework/api/Plugin.h"
#include "plugins/framework/application/PluginHostApp.h"
#include "support/JobTestSupport.h"
#include "support/PluginRegistrationTestSupport.h"
#include "support/PortUtils.h"

namespace dcp {
namespace {
using namespace std::chrono_literals;
using Json = nlohmann::json;
using execution_contract::ExecutionCode;
using execution_contract::ExecutionOutcome;

class CapturedHttpLog final : public spdlog::sinks::base_sink<std::mutex>
{
public:
    std::vector<std::string> Messages()
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return m_messages;
    }

private:
    void sink_it_(const spdlog::details::log_msg& message) override
    {
        m_messages.emplace_back(message.payload.data(), message.payload.size());
    }
    void flush_() override {}
    std::vector<std::string> m_messages;
};

/** @brief 正式 HTTP 监听上的分段上传；按真实 HTTP framing 判定完整响应。 */
class RawHttpUpload final
{
public:
    explicit RawHttpUpload(int port)
        : m_socket(socket(AF_INET, SOCK_STREAM, 0))
    {
        if (m_socket < 0) {
            throw std::runtime_error("集成测试 HTTP socket 创建失败");
        }
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_port = htons(static_cast<std::uint16_t>(port));
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        timeval timeout{3, 0};
        if (setsockopt(m_socket, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) != 0 ||
            setsockopt(m_socket, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout)) != 0 ||
            connect(m_socket, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0) {
            close(m_socket);
            throw std::runtime_error("集成测试 HTTP socket 连接或超时配置失败");
        }
    }

    ~RawHttpUpload() { close(m_socket); }
    RawHttpUpload(const RawHttpUpload&) = delete;
    RawHttpUpload& operator=(const RawHttpUpload&) = delete;

    void Send(std::string_view bytes)
    {
        while (!bytes.empty()) {
            const auto sent = send(m_socket, bytes.data(), bytes.size(), MSG_NOSIGNAL);
            if (sent < 0 && errno == EINTR) {
                continue;
            }
            if (sent <= 0) {
                throw std::runtime_error("集成测试 HTTP 分段请求发送失败");
            }
            bytes.remove_prefix(static_cast<std::size_t>(sent));
        }
    }

    bool HasIncomingData(std::chrono::milliseconds timeout) const
    {
        pollfd descriptor{m_socket, POLLIN, 0};
        const auto status = poll(&descriptor, 1, static_cast<int>(timeout.count()));
        if (status < 0) {
            throw std::runtime_error("集成测试 HTTP socket 等待失败");
        }
        return status > 0;
    }

    std::string ReadResponse()
    {
        std::string response;
        std::array<char, 4096> buffer{};
        for (;;) {
            const auto received = recv(m_socket, buffer.data(), buffer.size(), 0);
            if (received > 0) {
                response.append(buffer.data(), static_cast<std::size_t>(received));
                if (ResponseComplete(response)) {
                    return response;
                }
                continue;
            }
            if (received == 0 || (received < 0 && errno == ECONNRESET)) {
                if (!response.empty() && !ResponseComplete(response, true)) {
                    throw std::runtime_error("集成测试 HTTP 响应在完整帧到达前结束");
                }
                return response;
            }
            if (errno != EINTR) {
                throw std::runtime_error("集成测试 HTTP 响应未在期限内结束");
            }
        }
    }

    /** @brief 去除 HTTP framing，保留结果正文中的任意二进制字节。 */
    static std::string ResponseBody(const std::string& response)
    {
        const auto headerEnd = response.find("\r\n\r\n");
        if (headerEnd == std::string::npos || !ResponseComplete(response)) {
            throw std::runtime_error("集成测试 HTTP 响应尚未完整");
        }
        auto headers = response.substr(0, headerEnd);
        std::transform(headers.begin(), headers.end(), headers.begin(), [](unsigned char value) {
            return static_cast<char>(std::tolower(value));
        });
        if (headers.find("transfer-encoding: chunked") == std::string::npos) {
            return response.substr(headerEnd + 4);
        }
        std::string body;
        auto cursor = headerEnd + 4;
        for (;;) {
            const auto sizeEnd = response.find("\r\n", cursor);
            auto field = std::string_view(response).substr(cursor, sizeEnd - cursor);
            field = field.substr(0, field.find(';'));
            const auto length = ParseLength(field, 16);
            if (length == 0) {
                return body;
            }
            cursor = sizeEnd + 2;
            body.append(response, cursor, length);
            cursor += length + 2;
        }
    }

private:
    static std::size_t ParseLength(std::string_view value, int base)
    {
        std::size_t length = 0;
        const auto parsed = std::from_chars(value.data(), value.data() + value.size(), length, base);
        if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size()) {
            throw std::runtime_error("集成测试 HTTP 响应长度字段无效");
        }
        return length;
    }

    static bool ResponseComplete(std::string_view response, bool endOfInput = false)
    {
        const auto headerEnd = response.find("\r\n\r\n");
        if (headerEnd == std::string_view::npos) {
            if (response.size() > 64 * 1024) {
                throw std::runtime_error("集成测试 HTTP 响应头超过限制");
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
                throw std::runtime_error("集成测试 HTTP 响应头字段无效");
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
            // 没有长度的合法 close framing 只能由真实 EOF 定界。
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
                // 终止块后仍须收到空 trailer 行，或完整 trailer 字段及空行。
                return response.substr(cursor, 2) == "\r\n" ||
                       response.find("\r\n\r\n", cursor) != std::string_view::npos;
            }
            if (length > response.size() - cursor || response.size() - cursor - length < 2) {
                return false;
            }
            cursor += length;
            if (response.substr(cursor, 2) != "\r\n") {
                throw std::runtime_error("集成测试 HTTP 响应 chunked 边界无效");
            }
            cursor += 2;
        }
    }

    int m_socket;
};

struct EchoGate
{
    std::mutex mutex;
    std::condition_variable condition;
    bool release = false;
    std::string lastJobId;
    std::string lastOperation;
    std::atomic<int> calls{0};
};
class HttpEchoPlugin final : public plugin::Plugin
{
public:
    HttpEchoPlugin(PluginAdvertisement publication, std::shared_ptr<EchoGate> gate)
        : plugin::Plugin(publication.contract, publication.displayName, publication.publishedLimits)
        , m_gate(std::move(gate))
    {
    }
    dcp::plugin::ExecutorOutcome Execute(
        const plugin::ExecutionRequest& request, const plugin::PluginExecutionContext& context
    ) override
    {
        ++m_gate->calls;
        {
            std::lock_guard<std::mutex> lock(m_gate->mutex);
            m_gate->lastJobId = context.rootTaskId;
            m_gate->lastOperation = request.operation;
        }
        if (request.Input() == "block") {
            std::unique_lock<std::mutex> lock(m_gate->mutex);
            m_gate->condition.wait(lock, [this] { return m_gate->release; });
        }
        if (request.Input() == "fail") {
            return dcp::plugin::ExecutorOutcome::Failed(
                ExecutionCode::kExecutionFailed, "模拟算法失败", "外部有限诊断", 17
            );
        }
        if (request.operation == "calculate" && request.selectedOutputEncoding == PayloadEncoding::kBinary) {
            return dcp::plugin::ExecutorOutcome::Succeeded(std::string("binary\0", 7) + request.Input());
        }
        if (request.operation == "calculate" && request.selectedOutputEncoding == PayloadEncoding::kCbor) {
            // 模拟插件正文保持不透明，平台不解析或重编码CBOR载荷。
            return dcp::plugin::ExecutorOutcome::Succeeded(std::string("cbor\0", 5) + request.Input());
        }
        if (request.operation == "json.binary") {
            return dcp::plugin::ExecutorOutcome::Succeeded(std::string("BTL1\0", 5) + request.Input());
        }
        return dcp::plugin::ExecutorOutcome::Succeeded(request.Input());
    }

private:
    std::shared_ptr<EchoGate> m_gate;
};
class PlatformHttpServiceTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_directory = std::filesystem::temp_directory_path() / ("dcp-http-v2-" + GenerateUuidV4());
        PlatformOptions masterOptions;

        masterOptions.role = PlatformRole::kControl;
        masterOptions.httpPort = test::AllocateAvailablePort();
        m_httpPort = masterOptions.httpPort;
        masterOptions.rpcEndpoint = "127.0.0.1:" + std::to_string(test::AllocateAvailablePort());
        masterOptions.projection.dbPath = m_directory / "runtime.db";
        masterOptions.jobs.tombstoneRetention = 1s;
        masterOptions.dispatch.sweepInterval = 10ms;
        masterOptions.dispatch.maxPayloadSize = m_httpPayloadMaxLength;
        masterOptions.invocationTimeout = m_invocationTimeout;
        masterOptions.http.payloadMaxLength = m_httpPayloadMaxLength;
        masterOptions.http.maxBufferedPayloadSize = m_httpBodyBudget;
        m_master = std::make_unique<PlatformApp>(masterOptions);
        ASSERT_TRUE(m_master->Start());
        PlatformOptions workerOptions;

        workerOptions.projection.dbPath = m_directory / "worker-runtime.db";
        workerOptions.role = PlatformRole::kExecution;
        workerOptions.controlEndpoint = masterOptions.rpcEndpoint;
        workerOptions.rpcEndpoint = "127.0.0.1:" + std::to_string(test::AllocateAvailablePort());
        m_workerEndpoint = workerOptions.rpcEndpoint;
        workerOptions.registration.heartbeatInterval = 100ms;
        m_worker = std::make_unique<PlatformApp>(workerOptions);
        ASSERT_TRUE(m_worker->Start());
        m_client = std::make_unique<dcp::test::HttpClient>("127.0.0.1", masterOptions.httpPort);
        m_descriptor = test::MakeJobDescriptor();
        m_descriptor.contract.operations = m_operations;
        m_descriptor.publishedLimits = m_publishedLimits;
        plugin::PluginProcessOptions pluginOptions;

        pluginOptions.endpoint = "127.0.0.1:" + std::to_string(test::AllocateAvailablePort());
        pluginOptions.platformEndpoint = workerOptions.rpcEndpoint;
        pluginOptions.heartbeatInterval = 100ms;
        pluginOptions.executionTimeout = 0ms;
        m_plugin = std::make_unique<plugin::PluginHostApp>(pluginOptions, [this](std::string&) {
            return std::make_unique<HttpEchoPlugin>(m_descriptor, m_gate);
        });
        std::string error;
        ASSERT_TRUE(m_plugin->Start(error)) << error;
        const auto deadline = std::chrono::steady_clock::now() + 3s;
        bool online = false;
        while (std::chrono::steady_clock::now() < deadline) {
            const auto response = m_client->Request(brpc::HTTP_METHOD_GET, "/api/dcp/v4/plugins/test.binary");
            if (response.response && response.response->statusCode == 200) {
                online = true;
                break;
            }
            std::this_thread::sleep_for(5ms);
        }
        ASSERT_TRUE(online);
    }
    void TearDown() override
    {
        {
            std::lock_guard<std::mutex> lock(m_gate->mutex);
            m_gate->release = true;
        }
        m_gate->condition.notify_all();
        m_client.reset();
        if (m_master) {
            m_master->Close();
        }
        if (m_plugin) {
            EXPECT_TRUE(m_plugin->Stop());
        }
        if (m_worker) {
            m_worker->Stop();
        }
        if (m_master) {
            m_master->Stop();
        }
        m_plugin.reset();
        m_worker.reset();
        m_master.reset();
        std::filesystem::remove_all(m_directory);
    }
    test::HttpCallResult Invoke(const std::string& bytes)
    {
        return m_client->Request(
            brpc::HTTP_METHOD_POST, "/api/dcp/v4/plugins/test.binary/calculate", bytes, "application/x-protobuf"
        );
    }
    bool WaitCalls(int expected)
    {
        const auto deadline = std::chrono::steady_clock::now() + 3s;
        while (std::chrono::steady_clock::now() < deadline) {
            if (m_gate->calls.load() == expected) {
                return true;
            }
            std::this_thread::sleep_for(2ms);
        }
        return false;
    }
    bool WaitTaskDrain()
    {
        const auto deadline = std::chrono::steady_clock::now() + 3s;
        while (std::chrono::steady_clock::now() < deadline) {
            const auto response = m_client->Request(brpc::HTTP_METHOD_GET, "/api/dcp/v4/metrics");
            if (response.response && response.response->statusCode == 200) {
                const auto tasks = Json::parse(response.response->body).at("tasks");
                if (tasks.at("records") == 0 && tasks.at("active_calls") == 0) {
                    return true;
                }
            }
            std::this_thread::sleep_for(2ms);
        }
        return false;
    }
    void ExpectStandardResultHeaders(const test::HttpResponse& response, const std::string& contentType)
    {
        EXPECT_EQ(response.HeaderValue("Content-Type"), contentType);
        EXPECT_TRUE(response.HeaderValue("Content-Length").empty());
        EXPECT_EQ(response.HeaderValue("Transfer-Encoding"), "chunked");
        for (const auto& [name, value] : response.headers) {
            auto normalized = name;
            std::transform(normalized.begin(), normalized.end(), normalized.begin(), [](unsigned char byte) {
                return static_cast<char>(std::tolower(byte));
            });
            EXPECT_NE(normalized.rfind("dcp-", 0), 0U) << name << ": " << value;
        }
    }
    std::unique_ptr<plugin::PluginHostApp> StartPublication(PluginAdvertisement definition)
    {
        plugin::PluginProcessOptions options;

        options.endpoint = "127.0.0.1:" + std::to_string(test::AllocateAvailablePort());
        options.platformEndpoint = m_workerEndpoint;
        options.heartbeatInterval = 100ms;
        const auto pluginId = definition.contract.release.pluginId;
        const auto version = definition.contract.release.version;
        auto host = std::make_unique<plugin::PluginHostApp>(
            options, [definition = std::move(definition),
                      gate = m_gate](std::string&) { return std::make_unique<HttpEchoPlugin>(definition, gate); }
        );
        std::string error;
        if (!host->Start(error)) {
            throw std::runtime_error("新发布未启动：" + error);
        }
        const auto deadline = std::chrono::steady_clock::now() + 3s;
        while (std::chrono::steady_clock::now() < deadline) {
            const auto response = m_client->Request(brpc::HTTP_METHOD_GET, "/api/dcp/v4/plugins/" + pluginId);
            if (response.response && response.response->statusCode == 200) {
                const auto directory = Json::parse(response.response->body);
                for (const auto& release : directory.at("releases")) {
                    if (release.at("version") == version) {
                        return host;
                    }
                }
            }
            std::this_thread::sleep_for(5ms);
        }
        throw std::runtime_error("新发布未到达控制目录");
    }
    int m_httpPort = 0;
    std::size_t m_httpPayloadMaxLength = 2 * 1024 * 1024;
    std::size_t m_httpBodyBudget = 256 * 1024 * 1024;
    std::chrono::milliseconds m_invocationTimeout{120000};
    PluginPublishedLimits m_publishedLimits{1, 0, 0, 2 * 1024 * 1024, 2 * 1024 * 1024};
    std::string m_workerEndpoint;
    std::filesystem::path m_directory;
    PluginAdvertisement m_descriptor;
    std::vector<PluginOperation> m_operations{
        {"binary.copy", PayloadEncoding::kProtobuf, PayloadEncoding::kProtobuf},
        {"json.binary", PayloadEncoding::kJson, PayloadEncoding::kBinary},
        {"opaque.copy", PayloadEncoding::kBinary, PayloadEncoding::kBinary},
        {"calculate", PayloadEncoding::kProtobuf, PayloadEncoding::kProtobuf}
    };
    std::shared_ptr<EchoGate> m_gate = std::make_shared<EchoGate>();
    std::unique_ptr<PlatformApp> m_master;
    std::unique_ptr<PlatformApp> m_worker;
    std::unique_ptr<plugin::PluginHostApp> m_plugin;
    std::unique_ptr<dcp::test::HttpClient> m_client;
};
class PlatformHttpInputBudgetTest : public PlatformHttpServiceTest
{
protected:
    void SetUp() override
    {
        m_httpPayloadMaxLength = 5;
        m_httpBodyBudget = 5;
        // 第二根任务验证 HTTP 预算已归还，需显式容纳其输入等待首个业务执行退出。
        m_publishedLimits.maxQueuedTasks = 1;
        m_publishedLimits.maxQueuedInputBytes = 5;
        PlatformHttpServiceTest::SetUp();
    }
};

TEST_F(PlatformHttpInputBudgetTest, JobInputTransferReturnsHttpBudgetBeforeRootInvocationCompletes)
{
    RawHttpUpload first(m_httpPort);
    first.Send(
        "POST /api/dcp/v4/plugins/test.binary/calculate HTTP/1.1\r\nHost: localhost\r\n"
        "Content-Type: application/x-protobuf\r\nContent-Length: 5\r\nConnection: close\r\n\r\nblock"
    );
    ASSERT_TRUE(WaitCalls(1));
    EXPECT_FALSE(first.HasIncomingData(50ms));
    RawHttpUpload second(m_httpPort);
    second.Send(
        "POST /api/dcp/v4/plugins/test.binary/calculate HTTP/1.1\r\nHost: localhost\r\n"
        "Content-Type: application/x-protobuf\r\nContent-Length: 4\r\nConnection: close\r\n\r\nfail"
    );
    // 五字节预算无法同时持有两个输入；只有首个输入在Job接管后立即归还预算，第二根树才会接纳。
    const auto deadline = std::chrono::steady_clock::now() + 3s;
    bool bothAccepted = false;
    while (std::chrono::steady_clock::now() < deadline) {
        const auto metrics = m_client->Request(brpc::HTTP_METHOD_GET, "/api/dcp/v4/metrics");
        if (metrics.response && metrics.response->statusCode == 200 &&
            Json::parse(metrics.response->body).at("tasks").at("records") == 2) {
            bothAccepted = true;
            break;
        }
        if (second.HasIncomingData(2ms)) {
            break;
        }
    }
    EXPECT_TRUE(bothAccepted);
    EXPECT_EQ(m_gate->calls.load(), 1);
    {
        std::lock_guard<std::mutex> lock(m_gate->mutex);
        m_gate->release = true;
    }
    m_gate->condition.notify_all();
    const auto firstResponse = first.ReadResponse();
    EXPECT_NE(firstResponse.find(" 200 "), std::string::npos) << firstResponse;
    EXPECT_EQ(RawHttpUpload::ResponseBody(firstResponse), "block");
    const auto secondResponse = second.ReadResponse();
    ASSERT_NE(secondResponse.find(" 500 "), std::string::npos) << secondResponse;
    const auto failure = Json::parse(RawHttpUpload::ResponseBody(secondResponse));
    EXPECT_EQ(failure.at("error_code"), 301);
    EXPECT_EQ(failure.size(), 2U);
    EXPECT_EQ(m_gate->calls.load(), 2);
}

TEST_F(PlatformHttpServiceTest, MissingContentTypeIsRejectedBeforeBody)
{
    RawHttpUpload connection(m_httpPort);
    const std::string headers =
        "POST /api/dcp/v4/plugins/test.binary/calculate HTTP/1.1\r\n"
        "Host: localhost\r\nContent-Length: 4\r\nConnection: close\r\n\r\n";
    connection.Send(headers);
    // 只发送请求头：错误不得等声明的正文上传完成才拒绝。
    ASSERT_TRUE(connection.HasIncomingData(1s));
    EXPECT_EQ(m_gate->calls.load(), 0);
    EXPECT_NE(connection.ReadResponse().find(" 400 "), std::string::npos);
    EXPECT_EQ(m_gate->calls.load(), 0);
}

TEST_F(PlatformHttpServiceTest, PartialUploadsCreateNoJobAndCompleteBodyExecutesExactlyOnce)
{
    const std::string body("left\0end", 8);
    int completed = 0;
    for (const bool chunked : {false, true}) {
        SCOPED_TRACE(chunked);
        ASSERT_TRUE(WaitTaskDrain());
        const auto before = m_client->Request(brpc::HTTP_METHOD_GET, "/api/dcp/v4/metrics");
        if (!before.response) {
            FAIL() << "未收到完整 HTTP 响应：" << before.transportError;
        }
        const auto baseline = Json::parse(before.response->body);
        RawHttpUpload connection(m_httpPort);
        const auto framing = chunked ? "Transfer-Encoding: chunked" : "Content-Length: 8";
        connection.Send(
            "POST /api/dcp/v4/plugins/test.binary/calculate HTTP/1.1\r\nHost: localhost\r\n"
            "Content-Type: application/x-protobuf\r\n" +
            std::string(framing) + "\r\nConnection: close\r\n\r\n"
        );
        connection.Send(chunked ? "3\r\nlef\r\n" : "lef");
        EXPECT_FALSE(connection.HasIncomingData(100ms));
        EXPECT_EQ(m_gate->calls.load(), completed);
        const auto during = m_client->Request(brpc::HTTP_METHOD_GET, "/api/dcp/v4/metrics");
        if (!during.response) {
            FAIL() << "未收到完整 HTTP 响应：" << during.transportError;
        }
        const auto pending = Json::parse(during.response->body);
        EXPECT_EQ(pending.at("tasks").at("records"), baseline.at("tasks").at("records"));
        EXPECT_EQ(pending.at("result_delivery").at("buffered_size"), 0);
        if (chunked) {
            connection.Send("5\r\n" + body.substr(3) + "\r\n0\r\n\r\n");
        } else {
            connection.Send(std::string_view(body).substr(3));
        }
        const auto response = connection.ReadResponse();
        ASSERT_NE(response.find(" 200 "), std::string::npos) << response;
        EXPECT_EQ(RawHttpUpload::ResponseBody(response), body);
        EXPECT_EQ(m_gate->calls.load(), ++completed);
    }
}

TEST_F(PlatformHttpServiceTest, SynchronousResultsLeaveNoBufferedPayloadAfterHandoff)
{
    auto response = m_client->Request(brpc::HTTP_METHOD_GET, "/api/dcp/v4/metrics");
    if (!response.response) {
        FAIL() << "未收到完整 HTTP 响应：" << response.transportError;
    }
    ASSERT_EQ(response.response->statusCode, 200);
    const auto initial = Json::parse(response.response->body);
    EXPECT_FALSE(initial.contains("result_store"));
    EXPECT_EQ(initial.at("result_delivery").at("buffered_size"), 0);
    EXPECT_EQ(initial.at("result_delivery").at("entries"), 0);
    const auto delivery = initial.at("delivery");
    EXPECT_FALSE(delivery.contains("active_executions"));
    EXPECT_FALSE(delivery.contains("waiting_for_activity"));
    const auto projection = initial.at("worker_projection");
    EXPECT_TRUE(projection.at("available").is_boolean());
    EXPECT_TRUE(projection.at("converged").is_boolean());
    RawHttpUpload connection(m_httpPort);
    connection.Send(
        "POST /api/dcp/v4/plugins/test.binary/calculate HTTP/1.1\r\nHost: localhost\r\n"
        "Content-Type: application/x-protobuf\r\nContent-Length: 5\r\nConnection: close\r\n\r\nblock"
    );
    ASSERT_TRUE(WaitCalls(1));
    EXPECT_FALSE(connection.HasIncomingData(100ms));
    response = m_client->Request(brpc::HTTP_METHOD_GET, "/api/dcp/v4/metrics");
    if (!response.response) {
        FAIL() << "未收到完整 HTTP 响应：" << response.transportError;
    }
    const auto pending = Json::parse(response.response->body).at("result_delivery");
    EXPECT_EQ(pending.at("buffered_size"), 0);
    EXPECT_EQ(pending.at("entries"), 0);
    {
        std::lock_guard<std::mutex> lock(m_gate->mutex);
        m_gate->release = true;
    }
    m_gate->condition.notify_all();
    const auto result = connection.ReadResponse();
    ASSERT_NE(result.find(" 200 "), std::string::npos) << result;
    EXPECT_EQ(RawHttpUpload::ResponseBody(result), "block");
    response = m_client->Request(brpc::HTTP_METHOD_GET, "/api/dcp/v4/metrics");
    if (!response.response) {
        FAIL() << "未收到完整 HTTP 响应：" << response.transportError;
    }
    const auto published = Json::parse(response.response->body).at("result_delivery");
    EXPECT_EQ(published.at("buffered_size"), 0);
    EXPECT_EQ(published.at("entries"), 0);
    const auto head = m_client->Request(brpc::HTTP_METHOD_HEAD, "/api/dcp/v4/metrics");
    const auto rejected = m_client->Request(brpc::HTTP_METHOD_POST, "/api/dcp/v4/metrics", "", "application/json");
    if (!head.response) {
        FAIL() << "未收到完整 HTTP 响应：" << head.transportError;
    }
    if (!rejected.response) {
        FAIL() << "未收到完整 HTTP 响应：" << rejected.transportError;
    }
    EXPECT_EQ(head.response->statusCode, 200);
    EXPECT_EQ(rejected.response->statusCode, 405);
}

TEST_F(PlatformHttpServiceTest, BinaryBodyCrossesBothFormalRpcHopsAndReturnsDirectlyWithoutBase64)
{
    std::string bytes(1024 * 1024, '\0');
    for (std::size_t index = 0; index < bytes.size(); ++index) {
        bytes[index] = static_cast<char>(index % 256);
    }
    const auto result = Invoke(bytes);
    if (!result.response) {
        FAIL() << "未收到完整 HTTP 响应：" << result.transportError;
    }
    ASSERT_EQ(result.response->statusCode, 200) << result.response->body;
    EXPECT_EQ(result.response->body, bytes);
    ExpectStandardResultHeaders(*result.response, "application/x-protobuf");
    EXPECT_EQ(m_gate->calls.load(), 1);
    {
        std::lock_guard<std::mutex> lock(m_gate->mutex);
        EXPECT_EQ(m_gate->lastOperation, "calculate");
    }
}
class PlatformHttpJsonTest : public PlatformHttpServiceTest
{
protected:
    void SetUp() override
    {
        m_operations = {{"json.binary", PayloadEncoding::kJson, PayloadEncoding::kBinary}};
        PlatformHttpServiceTest::SetUp();
    }
};
TEST_F(PlatformHttpJsonTest, JsonInputReturnsOpaqueBinaryDirectlyAcrossBothRpcHops)
{
    const std::string input = "{\"NRz\":1,\"NRr\":1}";
    const auto response = m_client->Request(
        brpc::HTTP_METHOD_POST, "/api/dcp/v4/plugins/test.binary/calculate", input, "application/json"
    );
    if (!response.response) {
        FAIL() << "未收到完整 HTTP 响应：" << response.transportError;
    }
    ASSERT_EQ(response.response->statusCode, 200) << response.response->body;
    const auto bytes = std::string("BTL1\0", 5) + input;
    EXPECT_EQ(response.response->body, bytes);
    ExpectStandardResultHeaders(*response.response, "application/octet-stream");
    EXPECT_EQ(m_gate->calls.load(), 1);
    {
        std::lock_guard<std::mutex> lock(m_gate->mutex);
        EXPECT_EQ(m_gate->lastOperation, "json.binary");
    }
}

class PlatformHttpBinaryTest : public PlatformHttpServiceTest
{
protected:
    void SetUp() override
    {
        m_operations = {{"opaque.copy", PayloadEncoding::kBinary, PayloadEncoding::kBinary}};
        PlatformHttpServiceTest::SetUp();
    }
};
TEST_F(PlatformHttpBinaryTest, BinaryInputAndOutputPreserveNullBytesWithoutChangingProtobufEncoding)
{
    const std::string bytes("\0\1\xff\0", 4);
    const auto response = m_client->Request(
        brpc::HTTP_METHOD_POST, "/api/dcp/v4/plugins/test.binary/calculate", bytes, "application/octet-stream"
    );
    if (!response.response) {
        FAIL() << "未收到完整 HTTP 响应：" << response.transportError;
    }
    ASSERT_EQ(response.response->statusCode, 200) << response.response->body;
    EXPECT_EQ(response.response->body, bytes);
    ExpectStandardResultHeaders(*response.response, "application/octet-stream");
    {
        std::lock_guard<std::mutex> lock(m_gate->mutex);
        EXPECT_EQ(m_gate->lastOperation, "opaque.copy");
    }
}

TEST_F(PlatformHttpServiceTest, DiscoveryExposesOperationEncodingsAndWholeCapacityProfile)
{
    const auto response = m_client->Request(brpc::HTTP_METHOD_GET, "/api/dcp/v4/plugins");
    if (!response.response) {
        FAIL() << "未收到完整 HTTP 响应：" << response.transportError;
    }
    const auto directory = Json::parse(response.response->body);
    ASSERT_EQ(directory.at("plugins").size(), 1U);
    const auto& release = directory.at("plugins").at(0).at("releases").at(0);
    EXPECT_FALSE(release.contains("source"));
    EXPECT_FALSE(release.contains("adapter"));
    EXPECT_EQ(release.at("operations").at(0).at("input_encoding"), "protobuf");
    EXPECT_EQ(release.at("operations").at(0).at("output_encoding"), "protobuf");
    EXPECT_EQ(release.at("operations").at(1).at("input_encoding"), "json");
    EXPECT_EQ(release.at("operations").at(1).at("output_encoding"), "binary");
    EXPECT_EQ(release.at("operations").at(2).at("input_encoding"), "binary");
    EXPECT_EQ(release.at("operations").size(), 4U);
    EXPECT_EQ(release.at("operations").at(3).at("name"), "calculate");
    EXPECT_FALSE(release.at("operations").at(0).contains("input"));
    EXPECT_EQ(release.at("capacity_profiles").size(), 1U);
    EXPECT_EQ(release.at("capacity_profiles").at(0).at("max_running"), 1);
    EXPECT_EQ(release.at("capacity_profiles").at(0).at("max_queued"), 0);
    const auto details = m_client->Request(brpc::HTTP_METHOD_GET, "/api/dcp/v4/plugins/test.binary");
    if (!details.response) {
        FAIL() << "未收到完整 HTTP 响应：" << details.transportError;
    }
    EXPECT_EQ(Json::parse(details.response->body).at("releases").at(0), release);
    const auto head = m_client->Request(brpc::HTTP_METHOD_HEAD, "/api/dcp/v4/plugins/test.binary");
    if (!head.response) {
        FAIL() << "未收到完整 HTTP 响应：" << head.transportError;
    }
    EXPECT_EQ(head.response->statusCode, 200);
    EXPECT_TRUE(head.response->body.empty());
}
TEST_F(PlatformHttpServiceTest, DiscoveryAggregatesVersionsAndCapacityProfilesAndKeepsFirstDisplayName)
{
    auto higherCapacity = m_descriptor;
    higherCapacity.displayName = "A 后续容量展示";
    higherCapacity.publishedLimits = {2, 1, 64 * 1024, 512 * 1024, 1024 * 1024};
    auto higherCapacityHost = StartPublication(std::move(higherCapacity));
    auto older = m_descriptor;
    older.contract.release.version = "0.5";
    older.displayName = "Z 首个发布展示";
    auto olderHost = StartPublication(std::move(older));
    auto earlierPlugin = m_descriptor;
    earlierPlugin.contract.release.pluginId = "test.alpha";
    earlierPlugin.displayName = "另一个插件";
    auto earlierPluginHost = StartPublication(std::move(earlierPlugin));

    const auto response = m_client->Request(brpc::HTTP_METHOD_GET, "/api/dcp/v4/plugins");
    if (!response.response) {
        FAIL() << response.transportError;
    }
    ASSERT_EQ(response.response->statusCode, 200) << response.response->body;
    const auto directory = Json::parse(response.response->body);
    const auto& plugins = directory.at("plugins");
    ASSERT_EQ(plugins.size(), 2U);
    EXPECT_EQ(plugins.at(0).at("plugin_id"), "test.alpha");
    const auto& binary = plugins.at(1);
    EXPECT_EQ(binary.at("plugin_id"), "test.binary");
    EXPECT_EQ(binary.at("display_name"), "Z 首个发布展示");
    const auto& releases = binary.at("releases");
    ASSERT_EQ(releases.size(), 2U);
    EXPECT_EQ(releases.at(0).at("version"), "0.5");
    EXPECT_EQ(releases.at(1).at("version"), m_descriptor.contract.release.version);
    EXPECT_EQ(releases.at(0).at("operations"), releases.at(1).at("operations"));
    EXPECT_EQ(releases.at(0).at("operations").size(), m_operations.size());
    const Json originalProfile{
        {"max_running", 1},
        {"max_queued", 0},
        {"max_queued_size", 0},
        {"max_input_size", 2 * 1024 * 1024},
        {"max_result_size", 2 * 1024 * 1024}
    };
    const Json higherCapacityProfile{
        {"max_running", 2},
        {"max_queued", 1},
        {"max_queued_size", 64 * 1024},
        {"max_input_size", 512 * 1024},
        {"max_result_size", 1024 * 1024}
    };
    EXPECT_EQ(releases.at(0).at("capacity_profiles"), Json::array({originalProfile}));
    EXPECT_EQ(releases.at(1).at("capacity_profiles"), Json::array({originalProfile, higherCapacityProfile}));
    const auto details = m_client->Request(brpc::HTTP_METHOD_GET, "/api/dcp/v4/plugins/test.binary");
    if (!details.response) {
        FAIL() << details.transportError;
    }
    ASSERT_EQ(details.response->statusCode, 200) << details.response->body;
    EXPECT_EQ(Json::parse(details.response->body), binary);
    EXPECT_EQ(m_gate->calls.load(), 0);
    EXPECT_TRUE(earlierPluginHost->Stop());
    EXPECT_TRUE(olderHost->Stop());
    EXPECT_TRUE(higherCapacityHost->Stop());
}

TEST_F(PlatformHttpServiceTest, OptionalDisplayMetadataRoundTripsThroughRegistrationAndHttp)
{
    for (const auto& display : {std::string{}, std::string("显\0示\n\r\x1b", 10)}) {
        ASSERT_TRUE(m_plugin->Stop());
        m_descriptor.displayName = display;
        std::string error;
        ASSERT_TRUE(m_plugin->Start(error)) << error;
        const auto deadline = std::chrono::steady_clock::now() + 3s;
        bool observed = false;
        while (std::chrono::steady_clock::now() < deadline) {
            const auto response = m_client->Request(brpc::HTTP_METHOD_GET, "/api/dcp/v4/plugins/test.binary");
            if (response.response && response.response->statusCode == 200) {
                const auto publication = Json::parse(response.response->body);
                if (publication.at("display_name") == display) {
                    observed = true;
                    break;
                }
            }
            std::this_thread::sleep_for(5ms);
        }
        ASSERT_TRUE(observed);
        const auto result = Invoke("opaque");
        ASSERT_TRUE(result.response) << result.transportError;
        if (!result.response) {
            return;
        }
        EXPECT_EQ(result.response->statusCode, 200) << result.response->body;
        EXPECT_EQ(result.response->body, "opaque");
    }
}

TEST_F(PlatformHttpServiceTest, ContentTypeAndUnknownTargetsAreRejectedBeforeAlgorithm)
{
    auto response = m_client->Request(
        brpc::HTTP_METHOD_POST, "/api/dcp/v4/plugins/test.binary/calculate", "input",
        "application/x-protobuf,application/x-protobuf"
    );
    if (!response.response) {
        FAIL() << "未收到完整 HTTP 响应：" << response.transportError;
    }
    EXPECT_EQ(response.response->statusCode, 415);
    response = m_client->Request(
        brpc::HTTP_METHOD_POST, "/api/dcp/v4/plugins/test.absent/calculate", "input", "application/x-protobuf"
    );
    if (!response.response) {
        FAIL() << "未收到完整 HTTP 响应：" << response.transportError;
    }
    EXPECT_EQ(response.response->statusCode, 404);
    response = m_client->Request(
        brpc::HTTP_METHOD_POST, "/api/dcp/v4/plugins/test.binary/absent", "input", "application/x-protobuf"
    );
    if (!response.response) {
        FAIL() << "未收到完整 HTTP 响应：" << response.transportError;
    }
    EXPECT_EQ(response.response->statusCode, 404);
    response =
        m_client->Request(brpc::HTTP_METHOD_POST, "/api/dcp/v4/plugins/test.binary/calculate", "input", "text/plain");
    if (!response.response) {
        FAIL() << "未收到完整 HTTP 响应：" << response.transportError;
    }
    EXPECT_EQ(response.response->statusCode, 415);
    response = m_client->Request(
        brpc::HTTP_METHOD_POST, "/api/dcp/v4/plugins/test.binary/calculate", "{}", "application/json"
    );
    if (!response.response) {
        FAIL() << "未收到完整 HTTP 响应：" << response.transportError;
    }
    EXPECT_EQ(response.response->statusCode, 415);
    response = m_client->Request(
        brpc::HTTP_METHOD_POST, "/api/dcp/v3/plugins/test.binary/calculate", "input", "application/x-protobuf"
    );
    if (!response.response) {
        FAIL() << "未收到完整 HTTP 响应：" << response.transportError;
    }
    EXPECT_EQ(response.response->statusCode, 404);
    EXPECT_EQ(m_gate->calls.load(), 0);
}
TEST_F(PlatformHttpServiceTest, HighestPublicationWithoutDefaultRejectsAmbiguousPublicOperations)
{
    auto newest = m_descriptor;
    newest.contract.release.version = "2.0.0";
    newest.contract.release.version += "+other";
    newest.contract.operations.pop_back();
    auto host = StartPublication(std::move(newest));
    const auto response = m_client->Request(
        brpc::HTTP_METHOD_POST, "/api/dcp/v4/plugins/test.binary/calculate", "input", "application/x-protobuf"
    );
    if (!response.response) {
        FAIL() << "未收到完整 HTTP 响应：" << response.transportError;
    }
    EXPECT_EQ(response.response->statusCode, 400) << response.response->body;
    EXPECT_EQ(m_gate->calls.load(), 0);
    EXPECT_TRUE(host->Stop());
}
TEST_F(PlatformHttpServiceTest, HighestPublicationInsufficientCapacityDoesNotExecuteOlderVersion)
{
    auto newest = m_descriptor;
    newest.contract.release.version = "2.0.0";
    newest.contract.release.version += "+other";
    newest.publishedLimits.maxInputBytes = 1;
    auto host = StartPublication(std::move(newest));
    const auto response = m_client->Request(
        brpc::HTTP_METHOD_POST, "/api/dcp/v4/plugins/test.binary/calculate", "input", "application/x-protobuf"
    );
    if (!response.response) {
        FAIL() << "未收到完整 HTTP 响应：" << response.transportError;
    }
    EXPECT_EQ(response.response->statusCode, 503);
    EXPECT_EQ(m_gate->calls.load(), 0);
    EXPECT_TRUE(host->Stop());
}
TEST_F(PlatformHttpServiceTest, FailureReturnsOnlyPublicFieldsAndLogsInternalDiagnostic)
{
    const auto previous = spdlog::default_logger();
    const auto restore = butil::MakeScopeGuard([previous] { spdlog::set_default_logger(previous); });
    const auto sink = std::make_shared<CapturedHttpLog>();
    spdlog::set_default_logger(std::make_shared<spdlog::logger>("http-failure-test", sink));
    const auto response = Invoke("fail");
    if (!response.response) {
        FAIL() << "未收到完整 HTTP 响应：" << response.transportError;
    }
    ASSERT_EQ(response.response->statusCode, 500) << response.response->body;
    const auto status = Json::parse(response.response->body);
    EXPECT_EQ(status, (Json{{"error_code", 301}, {"error_message", "模拟算法失败"}}));
    EXPECT_TRUE(response.response->HeaderValue("X-Request-ID").empty());
    EXPECT_TRUE(response.response->HeaderValue("DCP-Job-Id").empty());
    std::string logs;
    for (const auto& line : sink->Messages()) {
        logs += line + "\n";
    }
    EXPECT_NE(logs.find("HTTP 计算失败：plugin_id=test.binary"), std::string::npos);
    EXPECT_NE(logs.find("job_id="), std::string::npos);
    EXPECT_NE(logs.find("request_id="), std::string::npos);
    EXPECT_NE(logs.find("耗时="), std::string::npos);
    EXPECT_NE(logs.find("return_code=17"), std::string::npos);
    EXPECT_NE(logs.find("外部有限诊断"), std::string::npos);
    EXPECT_EQ(logs.find("diagnostic_truncated"), std::string::npos);
    EXPECT_EQ(m_gate->calls.load(), 1);
}
TEST_F(PlatformHttpServiceTest, SynchronousResultHasNoPublicJobQueryDownloadOrCancel)
{
    const auto result = Invoke("bytes");
    if (!result.response) {
        FAIL() << "未收到完整 HTTP 响应：" << result.transportError;
    }
    ASSERT_EQ(result.response->statusCode, 200);
    EXPECT_EQ(result.response->body, "bytes");
    std::string job;
    {
        std::lock_guard<std::mutex> lock(m_gate->mutex);
        job = m_gate->lastJobId;
    }
    ASSERT_FALSE(job.empty());
    const auto path = "/api/dcp/v4/jobs/" + job;
    for (const auto& retiredPath : {path, path + "/result", path + "/cancel"}) {
        for (const auto method : {brpc::HTTP_METHOD_GET, brpc::HTTP_METHOD_HEAD, brpc::HTTP_METHOD_POST}) {
            const auto response = m_client->Request(method, retiredPath);
            if (!response.response) {
                FAIL() << "未收到完整 HTTP 响应：" << response.transportError;
            }
            EXPECT_EQ(response.response->statusCode, 404) << retiredPath;
        }
    }
}
class PlatformHttpDeadlineTest : public PlatformHttpServiceTest
{
protected:
    void SetUp() override
    {
        m_invocationTimeout = 100ms;
        PlatformHttpServiceTest::SetUp();
    }
};
TEST_F(PlatformHttpDeadlineTest, InvocationDeadlineStartsAfterProgressiveBodyCompletes)
{
    RawHttpUpload connection(m_httpPort);
    connection.Send(
        "POST /api/dcp/v4/plugins/test.binary/calculate HTTP/1.1\r\nHost: localhost\r\n"
        "Content-Type: application/x-protobuf\r\nContent-Length: 5\r\nConnection: close\r\n\r\n"
    );
    // 上传等待超过 100ms 调用期限；调用尚未发生，完整接收后应重新取得业务期限。
    EXPECT_FALSE(connection.HasIncomingData(200ms));
    EXPECT_EQ(m_gate->calls.load(), 0);
    connection.Send("bytes");
    const auto response = connection.ReadResponse();
    ASSERT_NE(response.find(" 200 "), std::string::npos) << response;
    EXPECT_EQ(RawHttpUpload::ResponseBody(response), "bytes");
    EXPECT_EQ(m_gate->calls.load(), 1);
}
TEST_F(PlatformHttpDeadlineTest, DeadlineReportsPossibleContinuedAlgorithmAndNeverRetries)
{
    const auto response = Invoke("block");
    if (!response.response) {
        FAIL() << "未收到完整 HTTP 响应：" << response.transportError;
    }
    ASSERT_EQ(response.response->statusCode, 504) << response.response->body;
    const auto status = Json::parse(response.response->body);
    EXPECT_EQ(status.at("error_code"), 402);
    EXPECT_EQ(status.size(), 2U);
    EXPECT_EQ(m_gate->calls.load(), 1);
    {
        std::lock_guard<std::mutex> lock(m_gate->mutex);
        m_gate->release = true;
    }
    m_gate->condition.notify_all();
    ASSERT_TRUE(WaitTaskDrain());
    const auto metrics = m_client->Request(brpc::HTTP_METHOD_GET, "/api/dcp/v4/metrics");
    if (!metrics.response) {
        FAIL() << "未收到完整 HTTP 响应：" << metrics.transportError;
    }
    const auto results = Json::parse(metrics.response->body).at("result_delivery");
    EXPECT_EQ(results.at("buffered_size"), 0) << "超时之后的迟到成功不能保留结果正文";
    EXPECT_EQ(results.at("entries"), 0);
    EXPECT_EQ(m_gate->calls.load(), 1);
}
TEST_F(PlatformHttpServiceTest, MethodAndPathValidationIsSharedByGetAndHead)
{
    const auto wrongMethod = m_client->Request(brpc::HTTP_METHOD_GET, "/api/dcp/v4/plugins/test.binary/calculate");
    if (!wrongMethod.response) {
        FAIL() << "未收到完整 HTTP 响应：" << wrongMethod.transportError;
    }
    EXPECT_EQ(wrongMethod.response->statusCode, 405);
    EXPECT_EQ(wrongMethod.response->HeaderValue("Allow"), "POST");
    const auto invalidId = m_client->Request(brpc::HTTP_METHOD_GET, "/api/dcp/v4/jobs/not-a-uuid");
    if (!invalidId.response) {
        FAIL() << "未收到完整 HTTP 响应：" << invalidId.transportError;
    }
    EXPECT_EQ(invalidId.response->statusCode, 404);
    const auto head = m_client->Request(brpc::HTTP_METHOD_HEAD, "/api/dcp/v4/plugins");
    if (!head.response) {
        FAIL() << "未收到完整 HTTP 响应：" << head.transportError;
    }
    EXPECT_EQ(head.response->statusCode, 200);
    EXPECT_TRUE(head.response->body.empty());
    const auto absent = m_client->Request(brpc::HTTP_METHOD_GET, "/api/dcp/v4/jobs/" + GenerateUuidV4());
    if (!absent.response) {
        FAIL() << "未收到完整 HTTP 响应：" << absent.transportError;
    }
    EXPECT_EQ(absent.response->statusCode, 404);
}
}  // namespace
}  // namespace dcp

namespace dcp {
namespace {
class PlatformHttpCborOnlyTest : public PlatformHttpServiceTest
{
protected:
    void SetUp() override
    {
        m_operations = {{"calculate", PayloadEncoding::kJson, PayloadEncoding::kCbor, {PayloadEncoding::kCbor}}};
        PlatformHttpServiceTest::SetUp();
    }
};
TEST_F(PlatformHttpCborOnlyTest, DefaultsAndExplicitCborPreserveBytesAndAdvertiseOneOutput)
{
    const std::string body = "{\"value\":7}";
    int calls = 0;
    for (const auto& accept :
         {std::optional<std::string>{}, std::optional<std::string>{"*/*"},
          std::optional<std::string>{"application/cbor"}, std::optional<std::string>{" \tAPPLICATION/CBOR\t "}}) {
        test::HttpHeaders headers;
        if (accept) {
            headers.emplace_back("Accept", *accept);
        }
        const auto result = m_client->Request(
            brpc::HTTP_METHOD_POST, "/api/dcp/v4/plugins/test.binary/calculate", body, "application/json", headers
        );
        ASSERT_TRUE(result.response) << result.transportError;
        ASSERT_EQ(result.response->statusCode, 200) << result.response->body;
        ExpectStandardResultHeaders(*result.response, "application/cbor");
        EXPECT_EQ(result.response->HeaderValue("Vary"), "Accept");
        EXPECT_EQ(result.response->body, std::string("cbor\0", 5) + body);
        EXPECT_EQ(m_gate->calls.load(), ++calls);
        ASSERT_TRUE(WaitTaskDrain());
    }
    const auto discovery = m_client->Request(brpc::HTTP_METHOD_GET, "/api/dcp/v4/plugins/test.binary");
    ASSERT_TRUE(discovery.response);
    const auto operation = Json::parse(discovery.response->body).at("releases").at(0).at("operations").at(0);
    EXPECT_EQ(operation.at("input_encoding"), "json");
    EXPECT_EQ(operation.at("output_encoding"), "cbor");
    EXPECT_EQ(operation.at("output_encodings"), Json::array({"cbor"}));
}
TEST_F(PlatformHttpCborOnlyTest, RejectsOtherOutputsAndCborInputWithoutEnteringPlugin)
{
    const std::string body = "{}";
    for (const auto* accept : {"application/json", "application/octet-stream", "application/x-protobuf"}) {
        const auto result = m_client->Request(
            brpc::HTTP_METHOD_POST, "/api/dcp/v4/plugins/test.binary/calculate", body, "application/json",
            {{"Accept", accept}}
        );
        ASSERT_TRUE(result.response) << result.transportError;
        EXPECT_EQ(result.response->statusCode, 406);
        EXPECT_EQ(result.response->HeaderValue("Content-Type"), "application/json");
        EXPECT_EQ(m_gate->calls.load(), 0);
    }
    const auto result = m_client->Request(
        brpc::HTTP_METHOD_POST, "/api/dcp/v4/plugins/test.binary/calculate", body, "application/cbor",
        {{"Accept", "application/cbor"}}
    );
    ASSERT_TRUE(result.response) << result.transportError;
    EXPECT_EQ(result.response->statusCode, 415);
    EXPECT_EQ(result.response->HeaderValue("Content-Type"), "application/json");
    EXPECT_EQ(m_gate->calls.load(), 0);
}

class PlatformHttpOutputSelectionTest : public PlatformHttpServiceTest
{
protected:
    void SetUp() override
    {
        m_operations = {
            {"calculate",
             PayloadEncoding::kJson,
             PayloadEncoding::kBinary,
             {PayloadEncoding::kJson, PayloadEncoding::kBinary}}
        };
        PlatformHttpServiceTest::SetUp();
    }
};
TEST_F(PlatformHttpOutputSelectionTest, MissingOrWildcardAcceptUsesTheDefaultAndOneMimeSelectsTheOutput)
{
    struct Case
    {
        std::optional<std::string> accept;
        std::string contentType;
        bool binary;
    };
    const std::vector<Case> cases{
        {std::nullopt, "application/octet-stream", true},
        {"*/*", "application/octet-stream", true},
        {" \t*/* \t", "application/octet-stream", true},
        {"application/json", "application/json", false},
        {"application/octet-stream", "application/octet-stream", true},
        {" \tAPPLICATION/JSON \t", "application/json", false},
        {" \tAPPLICATION/OCTET-STREAM \t", "application/octet-stream", true}
    };
    const std::string body = "{\"value\":7}";
    int calls = 0;
    for (const auto& item : cases) {
        SCOPED_TRACE(item.accept.value_or("缺失 Accept"));
        test::HttpHeaders headers;
        if (item.accept) {
            headers.emplace_back("Accept", *item.accept);
        }
        const auto result = m_client->Request(
            brpc::HTTP_METHOD_POST, "/api/dcp/v4/plugins/test.binary/calculate", body, "application/json", headers
        );
        ASSERT_TRUE(result.response) << result.transportError;
        ASSERT_EQ(result.response->statusCode, 200) << result.response->body;
        EXPECT_EQ(result.response->HeaderValue("Content-Type"), item.contentType);
        EXPECT_EQ(result.response->HeaderValue("Vary"), "Accept");
        const auto expected = item.binary ? std::string("binary\0", 7) + body : body;
        EXPECT_EQ(result.response->body, expected);
        EXPECT_EQ(m_gate->calls.load(), ++calls);
        ASSERT_TRUE(WaitTaskDrain());
    }
    const auto discovery = m_client->Request(brpc::HTTP_METHOD_GET, "/api/dcp/v4/plugins/test.binary");
    ASSERT_TRUE(discovery.response);
    const auto operation = Json::parse(discovery.response->body).at("releases").at(0).at("operations").at(0);
    EXPECT_EQ(operation.at("output_encoding"), "binary");
    EXPECT_EQ(operation.at("output_encodings"), (Json::array({"json", "binary"})));
}

TEST_F(PlatformHttpOutputSelectionTest, UnsupportedMimeListsParametersAndWildcardsReturn406WithoutExecution)
{
    const std::string body = "{\"value\":7}";
    for (const auto* accept :
         {"application/x-protobuf",
          "application/xml",
          "text/plain",
          "application/*",
          "*/json",
          "application/j*son",
          "application/json,application/octet-stream",
          "application/json,application/json",
          "application/json,",
          ",application/json",
          ",,",
          "application/json;q=1",
          "application/json;q=0",
          "application/json;q=1.5",
          "application/json;q=0.8,application/octet-stream;q=0.4",
          "application/json; charset=utf-8",
          "application/json;profile=unsupported",
          "application/json;",
          "*/*;q=1",
          "*/*,*/*"}) {
        SCOPED_TRACE(accept);
        const auto result = m_client->Request(
            brpc::HTTP_METHOD_POST, "/api/dcp/v4/plugins/test.binary/calculate", body, "application/json",
            {{"Accept", accept}}
        );
        ASSERT_TRUE(result.response) << result.transportError;
        EXPECT_EQ(result.response->statusCode, 406) << result.response->body;
        EXPECT_EQ(result.response->HeaderValue("Content-Type"), "application/json");
        EXPECT_EQ(Json::parse(result.response->body).at("error_code"), 106);
        EXPECT_EQ(m_gate->calls.load(), 0);
    }
}

TEST_F(PlatformHttpOutputSelectionTest, ExplicitEmptyWhitespaceAndRepeatedAcceptFieldsReturn406WithoutExecution)
{
    const std::string body = "{\"value\":7}";
    for (const auto* acceptFields :
         {"Accept:\r\n", "Accept: \t \r\n", "Accept: application/json\r\nAccept: application/octet-stream\r\n",
          "Accept: application/json\r\nAccept: application/json\r\n"}) {
        SCOPED_TRACE(acceptFields);
        RawHttpUpload upload(m_httpPort);
        upload.Send(
            std::string("POST /api/dcp/v4/plugins/test.binary/calculate HTTP/1.1\r\nHost: localhost\r\n") +
            "Content-Type: application/json\r\n" + acceptFields + "Content-Length: " + std::to_string(body.size()) +
            "\r\nConnection: close\r\n\r\n" + body
        );
        const auto response = upload.ReadResponse();
        EXPECT_NE(response.find(" 406 "), std::string::npos) << response;
        EXPECT_EQ(Json::parse(RawHttpUpload::ResponseBody(response)).at("error_code"), 106);
        EXPECT_EQ(m_gate->calls.load(), 0);
    }
}

TEST_F(PlatformHttpServiceTest, SingleProtobufOutputKeepsItsDefaultAndAcceptsOnlyItsExplicitMime)
{
    const std::string body("\0\1\xff\0", 4);
    int calls = 0;
    for (const auto& accept : std::vector<std::optional<std::string>>{
             std::nullopt, "*/*", "application/x-protobuf", " \tAPPLICATION/X-PROTOBUF \t"
         }) {
        SCOPED_TRACE(accept.value_or("缺失 Accept"));
        test::HttpHeaders headers;
        if (accept) {
            headers.emplace_back("Accept", *accept);
        }
        const auto result = m_client->Request(
            brpc::HTTP_METHOD_POST, "/api/dcp/v4/plugins/test.binary/calculate", body, "application/x-protobuf", headers
        );
        ASSERT_TRUE(result.response) << result.transportError;
        ASSERT_EQ(result.response->statusCode, 200) << result.response->body;
        EXPECT_EQ(result.response->body, body);
        ExpectStandardResultHeaders(*result.response, "application/x-protobuf");
        EXPECT_EQ(result.response->HeaderValue("Vary"), "Accept");
        EXPECT_EQ(m_gate->calls.load(), ++calls);
        ASSERT_TRUE(WaitTaskDrain());
    }
    for (const auto* accept : {"application/json", "application/octet-stream"}) {
        SCOPED_TRACE(accept);
        const auto result = m_client->Request(
            brpc::HTTP_METHOD_POST, "/api/dcp/v4/plugins/test.binary/calculate", body, "application/x-protobuf",
            {{"Accept", accept}}
        );
        ASSERT_TRUE(result.response) << result.transportError;
        EXPECT_EQ(result.response->statusCode, 406) << result.response->body;
        EXPECT_EQ(Json::parse(result.response->body).at("error_code"), 106);
        EXPECT_EQ(m_gate->calls.load(), calls);
    }
}
}  // namespace
}  // namespace dcp
