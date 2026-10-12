/** @brief 正式 Master、Worker 和统一插件宿主的二进制 HTTP v3 纵向合同。 */
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>

#include <arpa/inet.h>
#include <gtest/gtest.h>
#include <httplib.h>
#include <nlohmann/json.hpp>
#include <sys/socket.h>
#include <unistd.h>

#include "application/PlatformApp.h"
#include "contracts/PluginContract.h"
#include "infra/identity/Uuid.h"
#include "plugins/framework/application/PluginHostApp.h"
#include "support/JobTestSupport.h"
#include "support/PortUtils.h"

namespace dcp {
namespace {
using namespace std::chrono_literals;
using Json = nlohmann::json;
using execution_contract::ExecutionCode;
using execution_contract::ExecutionOutcome;
struct EchoGate
{
    std::mutex mutex;
    std::condition_variable condition;
    bool release = false;
    std::atomic<int> calls{0};
};
class HttpEchoExecutor final : public plugin::PluginExecutor
{
public:
    explicit HttpEchoExecutor(std::shared_ptr<EchoGate> gate)
        : m_gate(std::move(gate))
    {
    }
    dcp::plugin::ExecutorOutcome Execute(const plugin::ExecutionRequest& request, const plugin::PluginExecutionContext&)
        override
    {
        ++m_gate->calls;
        if (request.input.Bytes() == "block") {
            std::unique_lock<std::mutex> lock(m_gate->mutex);
            m_gate->condition.wait(lock, [this] { return m_gate->release; });
        }
        if (request.input.Bytes() == "fail") {
            return dcp::plugin::ExecutorOutcome::Failed(
                ExecutionCode::kExecutionFailed, "模拟算法失败", "外部有限诊断", 17
            );
        }
        return dcp::plugin::ExecutorOutcome::Succeeded(request.input.Bytes());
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
        masterOptions.results.directory = m_directory / "results";
        masterOptions.results.minFreeBytes = 0;
        masterOptions.results.maxResultBytes = 2 * 1024 * 1024;
        masterOptions.results.maxTotalBytes = 8 * 1024 * 1024;
        masterOptions.jobs.resultRetention = 500ms;
        masterOptions.jobs.tombstoneRetention = 1s;
        masterOptions.dispatch.sweepInterval = 10ms;
        masterOptions.dispatch.maxPayloadBytes = 2 * 1024 * 1024;
        masterOptions.http.payloadMaxLength = 2 * 1024 * 1024;
        m_master = std::make_unique<PlatformApp>(masterOptions);
        ASSERT_TRUE(m_master->Start());
        PlatformOptions workerOptions;
        workerOptions.role = PlatformRole::kExecution;
        workerOptions.controlEndpoint = masterOptions.rpcEndpoint;
        workerOptions.rpcEndpoint = "127.0.0.1:" + std::to_string(test::AllocateAvailablePort());
        workerOptions.registration.heartbeatInterval = 100ms;
        m_worker = std::make_unique<PlatformApp>(workerOptions);
        ASSERT_TRUE(m_worker->Start());
        m_client = std::make_unique<httplib::Client>("127.0.0.1", masterOptions.httpPort);
        m_client->set_read_timeout(3, 0);
        m_descriptor = test::MakeJobDescriptor();
        m_descriptor.limits = {1, 0, 0, 2 * 1024 * 1024, 2 * 1024 * 1024};
        plugin::PluginProcessOptions pluginOptions;
        pluginOptions.listenEndpoint = "127.0.0.1:" + std::to_string(test::AllocateAvailablePort());
        pluginOptions.advertiseEndpoint = pluginOptions.listenEndpoint;
        pluginOptions.platformEndpoint = workerOptions.rpcEndpoint;
        pluginOptions.heartbeatInterval = 100ms;
        pluginOptions.executionTimeout = 0ms;
        m_plugin = std::make_unique<plugin::PluginHostApp>(pluginOptions, [this](std::string&) {
            return std::optional<plugin::LoadedPlugin>{
                {{m_descriptor.release, m_descriptor.displayName, m_descriptor.operations, m_descriptor.limits},
                 std::make_unique<HttpEchoExecutor>(m_gate)}
            };
        });
        std::string error;
        ASSERT_TRUE(m_plugin->Start(error)) << error;
        const auto deadline = std::chrono::steady_clock::now() + 3s;
        bool online = false;
        while (std::chrono::steady_clock::now() < deadline) {
            const auto response = m_client->Get("/api/dcp/v3/plugins/test.binary");
            if (response && response->status == 200) {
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
    httplib::Headers Headers(const std::string& timeout = "3000") const
    {
        return {
            {"DCP-Plugin-Version", m_descriptor.release.version},
            {"DCP-Package-Digest", m_descriptor.release.packageDigest},
            {"DCP-Operation", "binary.copy"},
            {"DCP-Input-Schema", "binary.input"},
            {"DCP-Input-Schema-Version", "1"},
            {"DCP-Request-Id", "http-request-1"},
            {"DCP-Timeout-Ms", timeout},
            {"DCP-Max-Result-Bytes", "2097152"}
        };
    }
    Json Submit(const std::string& bytes, const std::string& timeout = "3000")
    {
        const auto response =
            m_client->Post("/api/dcp/v3/plugins/test.binary/jobs", Headers(timeout), bytes, "application/x-protobuf");
        if (!response || response->status != 202) {
            throw std::runtime_error("HTTP Job 未接纳");
        }
        return Json::parse(response->body);
    }
    Json WaitState(const std::string& statusUrl, const std::string& state)
    {
        std::string lastStatus = "尚未取得状态";
        const auto deadline = std::chrono::steady_clock::now() + 3s;
        while (std::chrono::steady_clock::now() < deadline) {
            const auto response = m_client->Get(statusUrl);
            if (response && response->status == 200) {
                const auto status = Json::parse(response->body);
                lastStatus = status.dump();
                if (status.at("state") == state) {
                    return status;
                }
            }
            std::this_thread::sleep_for(2ms);
        }
        throw std::runtime_error("HTTP Job 未达到预期状态：" + lastStatus);
    }
    int m_httpPort = 0;
    std::filesystem::path m_directory;
    PluginDefinition m_descriptor;
    std::shared_ptr<EchoGate> m_gate = std::make_shared<EchoGate>();
    std::unique_ptr<PlatformApp> m_master;
    std::unique_ptr<PlatformApp> m_worker;
    std::unique_ptr<plugin::PluginHostApp> m_plugin;
    std::unique_ptr<httplib::Client> m_client;
};
TEST_F(PlatformHttpServiceTest, InvalidSubmissionHeadersAreRejectedBeforeBodyArrives)
{
    const int descriptor = socket(AF_INET, SOCK_STREAM, 0);
    ASSERT_GE(descriptor, 0);
    const auto closeSocket = [](int* value) {
        close(*value);
        delete value;
    };
    const std::unique_ptr<int, decltype(closeSocket)> socketOwner(new int(descriptor), closeSocket);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(static_cast<std::uint16_t>(m_httpPort));
    ASSERT_EQ(inet_pton(AF_INET, "127.0.0.1", &address.sin_addr), 1);
    ASSERT_EQ(connect(descriptor, reinterpret_cast<const sockaddr*>(&address), sizeof(address)), 0);
    timeval timeout{1, 0};
    ASSERT_EQ(setsockopt(descriptor, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)), 0);
    const std::string headers =
        "POST /api/dcp/v3/plugins/test.binary/jobs HTTP/1.1\r\n"
        "Host: localhost\r\nContent-Length: 1048576\r\n"
        "Content-Type: application/x-protobuf\r\n\r\n";
    ASSERT_EQ(send(descriptor, headers.data(), headers.size(), 0), static_cast<ssize_t>(headers.size()));
    // 不发送任何 body；缺少 DCP 元数据仍须马上收到 400，不能等待一 MiB 数据。
    std::array<char, 1024> buffer{};
    const auto received = recv(descriptor, buffer.data(), buffer.size(), 0);
    ASSERT_GT(received, 0);
    EXPECT_NE(std::string(buffer.data(), static_cast<std::size_t>(received)).find("400"), std::string::npos);
    EXPECT_EQ(m_gate->calls.load(), 0);
}

TEST_F(PlatformHttpServiceTest, StorageMetricsObserveReservationsAndPublishedFilesWithoutChangingJobs)
{
    auto response = m_client->Get("/api/dcp/v3/metrics");
    ASSERT_TRUE(response);
    ASSERT_EQ(response->status, 200);
    EXPECT_EQ(Json::parse(response->body).at("result_store").at("used_bytes"), 0);
    const auto projection = Json::parse(response->body).at("worker_projection");
    EXPECT_TRUE(projection.at("available").is_boolean());
    EXPECT_TRUE(projection.at("converged").is_boolean());
    const auto accepted = Submit("block");
    const auto url = accepted.at("status_url").get<std::string>();
    WaitState(url, "running");
    response = m_client->Get("/api/dcp/v3/metrics");
    ASSERT_TRUE(response);
    const auto pending = Json::parse(response->body).at("result_store");
    EXPECT_EQ(pending.at("reserved_bytes"), 2 * 1024 * 1024);
    EXPECT_EQ(pending.at("used_bytes"), 2 * 1024 * 1024);
    {
        std::lock_guard<std::mutex> lock(m_gate->mutex);
        m_gate->release = true;
    }
    m_gate->condition.notify_all();
    WaitState(url, "succeeded");
    response = m_client->Get("/api/dcp/v3/metrics");
    ASSERT_TRUE(response);
    const auto published = Json::parse(response->body).at("result_store");
    EXPECT_EQ(published.at("reserved_bytes"), 0);
    EXPECT_EQ(published.at("used_bytes"), 5);
    EXPECT_EQ(published.at("cleanup_failures"), 0);
    const auto head = m_client->Head("/api/dcp/v3/metrics");
    const auto rejected = m_client->Post("/api/dcp/v3/metrics", "", "application/json");
    ASSERT_TRUE(head);
    ASSERT_TRUE(rejected);
    EXPECT_EQ(head->status, 200);
    EXPECT_EQ(rejected->status, 405);
}

TEST_F(PlatformHttpServiceTest, BinaryBodyCrossesBothFormalRpcHopsAndDownloadsWithoutBase64)
{
    std::string bytes(1024 * 1024, '\0');
    for (std::size_t index = 0; index < bytes.size(); ++index) {
        bytes[index] = static_cast<char>(index % 256);
    }
    const auto accepted = Submit(bytes);
    EXPECT_EQ(accepted.at("result_retention_ms"), 500);
    EXPECT_EQ(accepted.at("package_digest"), m_descriptor.release.packageDigest);
    const auto status = WaitState(accepted.at("status_url").get<std::string>(), "succeeded");
    EXPECT_FALSE(status.contains("result"));
    EXPECT_FALSE(status.contains("result_data"));
    EXPECT_LT(status.dump().size(), 2048U);
    EXPECT_EQ(status.at("result_bytes"), bytes.size());
    const auto host = m_plugin->Status();
    ASSERT_TRUE(host);
    if (!host) {
        return;
    }
    EXPECT_EQ(status.at("execution_receipt").at("plugin_instance_id"), host->instanceId);
    const auto result = m_client->Get(accepted.at("result_url").get<std::string>());
    ASSERT_TRUE(result);
    EXPECT_EQ(result->status, 200);
    EXPECT_EQ(result->body, bytes);
    EXPECT_EQ(result->get_header_value("Content-Type"), "application/x-protobuf");
    EXPECT_EQ(result->get_header_value("DCP-Plugin-Instance-Id"), host->instanceId);
    EXPECT_EQ(result->get_header_value("DCP-Result-Bytes"), std::to_string(bytes.size()));
    EXPECT_EQ(m_gate->calls.load(), 1);
}
TEST_F(PlatformHttpServiceTest, DiscoveryExposesExplicitSchemasAndWholeCapacityProfile)
{
    const auto response = m_client->Get("/api/dcp/v3/plugins");
    ASSERT_TRUE(response);
    const auto directory = Json::parse(response->body);
    ASSERT_EQ(directory.at("plugins").size(), 1U);
    const auto& release = directory.at("plugins").at(0).at("releases").at(0);
    EXPECT_FALSE(release.contains("source"));
    EXPECT_FALSE(release.contains("adapter"));
    EXPECT_EQ(release.at("operations").at(0).at("input").at("encoding"), "protobuf");
    EXPECT_EQ(release.at("capacity_profiles").size(), 1U);
    EXPECT_EQ(release.at("capacity_profiles").at(0).at("max_running"), 1);
    EXPECT_EQ(release.at("capacity_profiles").at(0).at("max_queued"), 0);
}
TEST_F(PlatformHttpServiceTest, InvalidDuplicateAndUnknownReleaseRequestsNeverReachAlgorithm)
{
    auto duplicate = Headers();
    duplicate.emplace("dcp-plugin-version", m_descriptor.release.version);
    auto response =
        m_client->Post("/api/dcp/v3/plugins/test.binary/jobs", duplicate, "input", "application/x-protobuf");
    ASSERT_TRUE(response);
    EXPECT_EQ(response->status, 400);
    auto wrong = Headers();
    wrong.erase("DCP-Package-Digest");
    wrong.emplace("DCP-Package-Digest", std::string(64, 'b'));
    response = m_client->Post("/api/dcp/v3/plugins/test.binary/jobs", wrong, "input", "application/x-protobuf");
    ASSERT_TRUE(response);
    EXPECT_EQ(response->status, 404);
    auto invalid = Headers("-1");
    response = m_client->Post("/api/dcp/v3/plugins/test.binary/jobs", invalid, "input", "application/x-protobuf");
    ASSERT_TRUE(response);
    EXPECT_EQ(response->status, 400);
    response = m_client->Post("/api/dcp/v3/plugins/test.binary/jobs", Headers(), "input", "text/plain");
    ASSERT_TRUE(response);
    EXPECT_EQ(response->status, 400);
    EXPECT_EQ(m_gate->calls.load(), 0);
}
TEST_F(PlatformHttpServiceTest, FailurePreservesExternalCodeAndDiagnosticsAndHasNoDownload)
{
    const auto accepted = Submit("fail");
    const auto status = WaitState(accepted.at("status_url").get<std::string>(), "failed");
    EXPECT_EQ(status.at("error").at("external_code"), 17);
    EXPECT_EQ(status.at("error").at("diagnostics"), "外部有限诊断");
    EXPECT_FALSE(status.at("error").at("execution_may_continue").get<bool>());
    EXPECT_FALSE(status.contains("result_bytes"));
    const auto result = m_client->Get(accepted.at("result_url").get<std::string>());
    ASSERT_TRUE(result);
    EXPECT_EQ(result->status, 409);
    EXPECT_EQ(m_gate->calls.load(), 1);
}
TEST_F(PlatformHttpServiceTest, SuccessfulResultExpiresWithGoneWhileSucceededStatusIsRetained)
{
    const auto accepted = Submit("bytes");
    const auto url = accepted.at("status_url").get<std::string>();
    const auto status = WaitState(url, "succeeded");
    EXPECT_TRUE(status.at("result_expires_at").is_number_integer());
    std::this_thread::sleep_for(600ms);
    const auto result = m_client->Get(accepted.at("result_url").get<std::string>());
    ASSERT_TRUE(result);
    EXPECT_EQ(result->status, 410);
    const auto expired = m_client->Get(url);
    ASSERT_TRUE(expired);
    EXPECT_EQ(expired->status, 200);
    EXPECT_TRUE(Json::parse(expired->body).at("result_expired").get<bool>());
}
TEST_F(PlatformHttpServiceTest, DeadlineReportsPossibleContinuedAlgorithmAndNeverRetries)
{
    const auto accepted = Submit("block", "100");
    const auto status = WaitState(accepted.at("status_url").get<std::string>(), "timed_out");
    EXPECT_TRUE(status.at("error").at("execution_may_continue").get<bool>());
    EXPECT_EQ(m_gate->calls.load(), 1);
    {
        std::lock_guard<std::mutex> lock(m_gate->mutex);
        m_gate->release = true;
    }
    m_gate->condition.notify_all();
    std::this_thread::sleep_for(30ms);
    const auto late = WaitState(accepted.at("status_url").get<std::string>(), "timed_out");
    EXPECT_FALSE(late.contains("result_bytes"));
}
TEST_F(PlatformHttpServiceTest, MethodAndPathValidationIsSharedByGetAndHead)
{
    const auto wrongMethod = m_client->Get("/api/dcp/v3/plugins/test.binary/jobs");
    ASSERT_TRUE(wrongMethod);
    EXPECT_EQ(wrongMethod->status, 405);
    EXPECT_EQ(wrongMethod->get_header_value("Allow"), "POST");
    const auto invalidId = m_client->Get("/api/dcp/v3/jobs/not-a-uuid");
    ASSERT_TRUE(invalidId);
    EXPECT_EQ(invalidId->status, 404);
    const auto head = m_client->Head("/api/dcp/v3/plugins");
    ASSERT_TRUE(head);
    EXPECT_EQ(head->status, 200);
    EXPECT_TRUE(head->body.empty());
    const auto absent = m_client->Get("/api/dcp/v3/jobs/" + GenerateUuidV4());
    ASSERT_TRUE(absent);
    EXPECT_EQ(absent->status, 404);
}
}  // namespace
}  // namespace dcp
