/** @brief 正式 Master 的投影降级、所有权、启动回滚和 Job 重启边界。 */
#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>

#include <brpc/channel.h>
#include <brpc/closure_guard.h>
#include <brpc/controller.h>
#include <brpc/server.h>
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include <sqlite3.h>
#include <unistd.h>

#include "HttpClient.h"
#include "application/PlatformApp.h"
#include "contracts/PluginRegistration.h"
#include "dcp/ProtocolVersion.h"
#include "infra/identity/Uuid.h"
#include "infra/net/Endpoint.h"
#include "node_control.pb.h"
#include "node_execution.pb.h"
#include "plugins/framework/application/PluginHostApp.h"
#include "support/JobTestSupport.h"
#include "support/PluginAdvertisementTestSupport.h"
#include "support/PortUtils.h"
#include "task_lifecycle.pb.h"
#include "transport/ExecutionCodec.h"

namespace dcp {
namespace {
using namespace std::chrono_literals;
using Json = nlohmann::json;
std::optional<std::string> Query(const std::filesystem::path& path, const std::string& sql)
{
    sqlite3* rawDatabase = nullptr;
    const auto opened = sqlite3_open_v2(path.c_str(), &rawDatabase, SQLITE_OPEN_READONLY, nullptr);
    const std::unique_ptr<sqlite3, decltype(&sqlite3_close)> database(rawDatabase, &sqlite3_close);
    if (opened != SQLITE_OK) {
        return std::nullopt;
    }
    sqlite3_stmt* rawStatement = nullptr;
    const auto prepared = sqlite3_prepare_v2(database.get(), sql.c_str(), -1, &rawStatement, nullptr);
    const std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> statement(rawStatement, &sqlite3_finalize);
    if (prepared != SQLITE_OK || sqlite3_step(statement.get()) != SQLITE_ROW) {
        return std::nullopt;
    }
    const auto* value = sqlite3_column_text(statement.get(), 0);
    return value ? std::optional<std::string>(reinterpret_cast<const char*>(value)) : std::nullopt;
}
class ProjectionWorker final : public dcp::node::NodeExecutionService
{
public:
    ~ProjectionWorker() override
    {
        m_server.Stop(0);
        m_server.Join();
    }
    bool Start()
    {
        return m_server.AddService(this, brpc::SERVER_DOESNT_OWN_SERVICE) == 0 &&
               m_server.Start("127.0.0.1:0", nullptr) == 0;
    }
    std::string Endpoint() const { return "127.0.0.1:" + std::to_string(m_server.listen_address().port); }
    void WorkerProbe(
        google::protobuf::RpcController*, const dcp::node::WorkerProbeRequest*,
        dcp::node::WorkerProbeResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        std::this_thread::sleep_for(probeDelay);
        response->set_protocol_version(protocol::kRpcVersion);
        response->set_instance_id(instanceId);
        response->set_capacity(1);
    }
    bool Register(int controlPort)
    {
        brpc::Channel channel;
        brpc::ChannelOptions options;
        options.timeout_ms = 1000;
        options.max_retry = 0;
        if (channel.Init(("127.0.0.1:" + std::to_string(controlPort)).c_str(), &options) != 0) {
            return false;
        }
        dcp::node::NodeControlService_Stub stub(&channel);
        dcp::node::RegisterWorkerRequest request;
        request.set_protocol_version(protocol::kRpcVersion);
        request.set_endpoint(Endpoint());
        request.set_instance_id(instanceId);
        request.set_capacity(1);
        dcp::node::RegisterWorkerResponse response;
        brpc::Controller controller;
        stub.RegisterWorker(&controller, &request, &response, nullptr);
        if (controller.Failed() || !response.success()) {
            return false;
        }
        dcp::node::ReportPluginsChunkRequest report;

        report.set_report_sequence(++reportSequence);
        report.set_endpoint(Endpoint());
        report.set_instance_id(instanceId);
        report.set_total_plugins(1);
        report.set_finish(true);
        protocol::WriteInstanceAdvertisement(
            PluginInstanceAdvertisement{
                pluginInstanceId, Endpoint(), "投影测试插件", dcp::test::AdvertisePublication(descriptor)
            },
            report.add_plugins()
        );
        dcp::node::ReportPluginsChunkResponse reportResponse;
        brpc::Controller reportController;
        stub.ReportPluginsChunk(&reportController, &report, &reportResponse, nullptr);
        return !reportController.Failed() && reportResponse.success() && reportResponse.committed();
    }
    std::uint64_t reportSequence = 0;
    std::chrono::milliseconds probeDelay{0};
    PluginAdvertisement descriptor = test::MakeJobDescriptor();
    std::string instanceId = GenerateUuidV4();
    std::string pluginInstanceId = GenerateUuidV4();

private:
    brpc::Server m_server;
};
class PlatformEndToEndTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_directory = std::filesystem::temp_directory_path() / ("dcp-master-system-" + GenerateUuidV4());
        std::filesystem::create_directories(m_directory);
        m_options.role = PlatformRole::kControl;
        m_options.httpPort = test::AllocateAvailablePort();
        m_options.rpcEndpoint = "127.0.0.1:" + std::to_string(test::AllocateAvailablePort());
        m_options.projection.dbPath = m_directory / "runtime.db";
        m_options.results.directory = m_directory / "results";
        m_options.results.minFreeSize = 0;
        m_options.jobs.resultRetention = 1s;
        m_master = std::make_unique<PlatformApp>(m_options);
    }
    void TearDown() override
    {
        m_master.reset();
        std::filesystem::remove_all(m_directory);
    }
    PlatformOptions m_options = [] {
        PlatformOptions profile;
        profile.memoryMaxBytes = 2ULL * 1024 * 1024 * 1024;
        profile.managedMemoryBytes = 1024ULL * 1024 * 1024;
        return profile;
    }();
    std::filesystem::path m_directory;
    std::unique_ptr<PlatformApp> m_master;
};
TEST_F(PlatformEndToEndTest, RuntimeProjectionTracksExactReleaseAndRejectsSecondOwner)
{
    ASSERT_TRUE(m_master->Start());
    const auto db = m_options.projection.dbPath;
    // ready 随后台完整快照提交，启动返回不等于运维数据库已完成这次异步写入。
    const auto readyDeadline = std::chrono::steady_clock::now() + 2s;
    auto projectedReady = Query(db, "SELECT ready FROM runtime_meta");
    while (projectedReady != "1" && std::chrono::steady_clock::now() < readyDeadline) {
        std::this_thread::sleep_for(2ms);
        projectedReady = Query(db, "SELECT ready FROM runtime_meta");
    }
    ASSERT_EQ(projectedReady, "1");
    EXPECT_EQ(Query(db, "SELECT owner_pid FROM runtime_meta"), std::to_string(getpid()));
    ProjectionWorker worker;
    ASSERT_TRUE(worker.Start());
    {
        // 显式阻塞后台投影；目录登记和完整实例报告的 ACK 不能依赖 SQLite 写入完成。
        sqlite3* rawBlocker = nullptr;
        const auto opened = sqlite3_open_v2(db.c_str(), &rawBlocker, SQLITE_OPEN_READWRITE, nullptr);
        const std::unique_ptr<sqlite3, decltype(&sqlite3_close)> blocker(rawBlocker, &sqlite3_close);
        ASSERT_EQ(opened, SQLITE_OK);
        ASSERT_EQ(sqlite3_busy_timeout(blocker.get(), 1000), SQLITE_OK);
        ASSERT_EQ(sqlite3_exec(blocker.get(), "BEGIN IMMEDIATE", nullptr, nullptr, nullptr), SQLITE_OK);
        ASSERT_TRUE(worker.Register(net::ParseEndpoint("测试控制节点", m_options.rpcEndpoint).port));
        EXPECT_TRUE(m_master->IsNodeRegistered(worker.Endpoint()));
        EXPECT_EQ(Query(db, "SELECT COUNT(*) FROM plugin_runtime"), "0");
        ASSERT_EQ(sqlite3_exec(blocker.get(), "COMMIT", nullptr, nullptr, nullptr), SQLITE_OK);
    }
    const std::string projectionSql =
        "SELECT w.status || '|' || w.worker_instance_id || '|' || p.plugin_id "
        "FROM worker_runtime w JOIN plugin_runtime p ON p.worker_endpoint = w.worker_endpoint";
    const auto expectedProjection = "ONLINE|" + worker.instanceId + "|test.binary";
    std::optional<std::string> projected;
    const auto deadline = std::chrono::steady_clock::now() + 2s;
    do {
        projected = Query(db, projectionSql);
        if (projected == expectedProjection) {
            break;
        }
        std::this_thread::sleep_for(2ms);
    } while (std::chrono::steady_clock::now() < deadline);
    ASSERT_EQ(projected, expectedProjection);
    auto other = m_options;
    other.httpPort = test::AllocateAvailablePort();
    other.rpcEndpoint = "127.0.0.1:" + std::to_string(test::AllocateAvailablePort());
    PlatformApp contender(other);
    EXPECT_FALSE(contender.Start());
    EXPECT_EQ(Query(db, "SELECT ready FROM runtime_meta"), "1");
    dcp::test::HttpClient client("127.0.0.1", m_options.httpPort);
    const auto directory = client.Request(brpc::HTTP_METHOD_GET, "/api/dcp/v4/plugins");
    if (!directory.response.has_value()) {
        FAIL() << directory.transportError;
    }
    EXPECT_EQ(directory.response->statusCode, 200);
    m_master->Stop();
    EXPECT_EQ(Query(db, "SELECT ready FROM runtime_meta"), "0");
}
TEST_F(PlatformEndToEndTest, UnavailableOperationalProjectionStillAllowsMasterStartup)
{
    const auto file = m_directory / "not-a-directory";
    std::ofstream(file) << "非目录";
    m_options.projection.dbPath = file / "runtime.db";
    m_master = std::make_unique<PlatformApp>(m_options);
    EXPECT_TRUE(m_master->Start());
    m_master->Stop();
}

TEST_F(PlatformEndToEndTest, ConfiguredNodeProbeTimeoutBoundsRegistration)
{
    m_options.nodeRpc.probeTimeout = 20ms;
    m_master = std::make_unique<PlatformApp>(m_options);
    ASSERT_TRUE(m_master->Start());
    ProjectionWorker worker;
    worker.probeDelay = 150ms;
    ASSERT_TRUE(worker.Start());
    EXPECT_FALSE(worker.Register(net::ParseEndpoint("测试控制节点", m_options.rpcEndpoint).port));
    EXPECT_FALSE(m_master->IsNodeRegistered(worker.Endpoint()));
}
TEST_F(PlatformEndToEndTest, ListenerFailureRollsBackReadyAndReleasesResultDirectory)
{
    brpc::Server occupied;
    ASSERT_EQ(occupied.Start(m_options.httpPort, nullptr), 0);
    EXPECT_FALSE(m_master->Start());
    EXPECT_EQ(Query(m_options.projection.dbPath, "SELECT ready FROM runtime_meta"), "0");
    occupied.Stop(0);
    occupied.Join();
    EXPECT_TRUE(m_master->Start());
    m_master->Stop();
}
TEST_F(PlatformEndToEndTest, MasterRestartKeepsSynchronousResultsAndRetiredJobsOutOfPublicRoutes)
{
    ASSERT_TRUE(m_master->Start());
    PlatformOptions executionOptions;
    executionOptions.memoryMaxBytes = 2ULL * 1024 * 1024 * 1024;
    executionOptions.managedMemoryBytes = 1024ULL * 1024 * 1024;
    executionOptions.role = PlatformRole::kExecution;
    executionOptions.rpcEndpoint = "127.0.0.1:" + std::to_string(test::AllocateAvailablePort());
    executionOptions.controlEndpoint = m_options.rpcEndpoint;
    executionOptions.payloadDirectory = m_directory / "execution-payload";
    executionOptions.registration.heartbeatInterval = 100ms;
    PlatformApp execution(executionOptions);
    ASSERT_TRUE(execution.Start());
    class Echo final : public plugin::Plugin
    {
    public:
        Echo()
            : plugin::Plugin(
                  test::MakeJobDescriptor().contract, test::MakeJobDescriptor().displayName,
                  test::MakeJobDescriptor().publishedLimits
              )
        {
        }
        plugin::ExecutorOutcome Execute(const plugin::ExecutionRequest& request, const plugin::PluginExecutionContext&)
            override
        {
            return plugin::ExecutorOutcome::Succeeded(request.Input());
        }
    };
    plugin::PluginProcessOptions options;
    options.memoryMaxBytes = 2ULL * 1024 * 1024 * 1024;
    options.managedMemoryBytes = 1024ULL * 1024 * 1024;
    options.listenEndpoint = "127.0.0.1:" + std::to_string(test::AllocateAvailablePort());
    options.advertiseEndpoint = options.listenEndpoint;
    options.platformEndpoint = executionOptions.rpcEndpoint;
    options.heartbeatInterval = 100ms;
    plugin::PluginHostApp host(options, [](std::string&) { return std::make_unique<Echo>(); });
    std::string error;
    ASSERT_TRUE(host.Start(error)) << error;
    dcp::test::HttpClient client("127.0.0.1", m_options.httpPort);
    const auto waitDiscovered = [&client] {
        const auto limit = std::chrono::steady_clock::now() + 3s;
        while (std::chrono::steady_clock::now() < limit) {
            const auto response = client.Request(brpc::HTTP_METHOD_GET, "/api/dcp/v4/plugins/test.binary");
            if (response.response && response.response->statusCode == 200) {
                return true;
            }
            std::this_thread::sleep_for(5ms);
        }
        return false;
    };
    ASSERT_TRUE(waitDiscovered());
    const auto submit = client.Request(
        brpc::HTTP_METHOD_POST, "/api/dcp/v4/plugins/test.binary/calculate", "bytes", "application/x-protobuf"
    );
    if (!submit.response.has_value()) {
        FAIL() << submit.transportError;
    }
    ASSERT_EQ(submit.response->statusCode, 200) << submit.response->body;
    EXPECT_EQ(submit.response->body, "bytes");
    EXPECT_EQ(submit.response->HeaderValue("Content-Length"), "5");
    EXPECT_TRUE(submit.response->HeaderValue("DCP-Job-Id").empty());
    const auto job = GenerateUuidV4();
    const auto url = "/api/dcp/v4/jobs/" + job;
    const auto retired = client.Request(brpc::HTTP_METHOD_GET, url);
    if (!retired.response.has_value()) {
        FAIL() << retired.transportError;
    }
    EXPECT_EQ(retired.response->statusCode, 404);
    bool exited = false;
    const auto exitDeadline = std::chrono::steady_clock::now() + 3s;
    while (std::chrono::steady_clock::now() < exitDeadline) {
        const auto metrics = client.Request(brpc::HTTP_METHOD_GET, "/api/dcp/v4/metrics");
        if (metrics.response && metrics.response->statusCode == 200) {
            const auto snapshot = Json::parse(metrics.response->body);
            if (snapshot.at("tasks").at("records") == 0 && execution.ExecutionStates().empty()) {
                exited = true;
                break;
            }
        }
        std::this_thread::sleep_for(5ms);
    }
    ASSERT_TRUE(exited) << "重启前应确认控制与执行账本的真实退出、通信尾部和确认完成";
    m_master->Stop();
    ASSERT_TRUE(m_master->Start());
    const auto old = client.Request(brpc::HTTP_METHOD_GET, url);
    if (!old.response.has_value()) {
        FAIL() << old.transportError;
    }
    EXPECT_EQ(old.response->statusCode, 404);
    const auto oldResult = client.Request(brpc::HTTP_METHOD_GET, url + "/result");
    if (!oldResult.response.has_value()) {
        FAIL() << oldResult.transportError;
    }
    EXPECT_EQ(oldResult.response->statusCode, 404);
    EXPECT_TRUE(waitDiscovered());
    const auto current = client.Request(
        brpc::HTTP_METHOD_POST, "/api/dcp/v4/plugins/test.binary/calculate", "new", "application/x-protobuf"
    );
    if (!current.response.has_value()) {
        FAIL() << current.transportError;
    }
    EXPECT_EQ(current.response->statusCode, 200) << current.response->body;
    EXPECT_EQ(current.response->body, "new");
    EXPECT_EQ(current.response->HeaderValue("Content-Length"), "3");
    EXPECT_TRUE(current.response->HeaderValue("DCP-Job-Id").empty());
    EXPECT_TRUE(host.Stop());
    EXPECT_TRUE(execution.Stop());
}
}  // namespace
}  // namespace dcp
