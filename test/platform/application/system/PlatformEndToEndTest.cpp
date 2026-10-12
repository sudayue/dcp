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
#include <httplib.h>
#include <nlohmann/json.hpp>
#include <sqlite3.h>
#include <unistd.h>

#include "application/PlatformApp.h"
#include "contracts/PluginContract.h"
#include "infra/identity/Uuid.h"
#include "infra/net/Endpoint.h"
#include "node_control_v8.pb.h"
#include "node_execution_v8.pb.h"
#include "platform/node/TaskControlRpcBinding.h"
#include "support/ExecutionResultTestSupport.h"
#include "support/JobTestSupport.h"
#include "support/PluginAdvertisementTestSupport.h"
#include "support/PortUtils.h"
#include "transport/ExecutionCodec.h"
#include "transport/TaskInvocationClient.h"
#include "transport/TaskStream.h"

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
class ProjectionWorker final : public node::v8::NodeExecutionService
{
public:
    ProjectionWorker()
    {
        m_directory = std::filesystem::temp_directory_path() / ("dcp-projection-stream-" + GenerateUuidV4());
        payload::FileStoreOptions storage;
        storage.directory = m_directory;
        storage.minFreeBytes = 0;
        m_streams = std::make_unique<TaskStream>(TaskStreamOptions{std::make_shared<payload::FileStore>(storage)});
    }
    ~ProjectionWorker() override
    {
        m_streams->Close();
        EXPECT_TRUE(m_streams->WaitDrained(1s));
        m_server.Stop(0);
        m_server.Join();
        m_streams.reset();
        std::filesystem::remove_all(m_directory);
    }
    bool Start()
    {
        return m_server.AddService(this, brpc::SERVER_DOESNT_OWN_SERVICE) == 0 &&
               m_server.Start("127.0.0.1:0", nullptr) == 0;
    }
    std::string Endpoint() const { return "127.0.0.1:" + std::to_string(m_server.listen_address().port); }
    void WorkerProbe(
        google::protobuf::RpcController*, const node::v8::WorkerProbeRequest*, node::v8::WorkerProbeResponse* response,
        google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        std::this_thread::sleep_for(probeDelay);
        response->set_protocol_version(8);
        response->set_instance_id(instanceId);
        response->set_capacity(1);
    }
    void Execute(
        google::protobuf::RpcController* controller, const execution::v8::ExecuteRequest* request,
        execution::v8::ExecuteResponse* response, google::protobuf::Closure* done
    ) override
    {
        struct ExitReport
        {
            std::string endpoint;
            std::optional<std::string> taskId;
            std::string controlId;
            std::string nodeId;
            ~ExitReport()
            {
                if (taskId) {
                    TaskInvocationClient(endpoint, BindTaskControlRpc(), nodeId)
                        .Report({*taskId, execution_contract::ExecutionPhase::kDrained, {}, {}, {}}, controlId);
                }
            }
        } exited{m_controlEndpoint, std::nullopt, {}, {}};
        brpc::ClosureGuard guard(done);
        std::string error;
        auto invocation = protocol::v8::ReadInvocation(*request, 1024, error);
        if (!invocation) {
            static_cast<brpc::Controller*>(controller)->SetFailed("测试输入无效");
            return;
        }
        exited.taskId = invocation->binding.taskId;
        exited.controlId = invocation->binding.controlInstanceId;
        exited.nodeId = instanceId;
        protocol::v8::WriteOutcome(
            request->request_id(), execution_contract::MakePluginSelection(*invocation),
            descriptor.operations.front().output, pluginInstanceId,
            dcp::test::CompleteExecutorResult(
                dcp::plugin::ExecutorOutcome::Succeeded(invocation->request.input.Bytes()),
                execution_contract::MakePluginSelection(*invocation), descriptor.operations.front().output,
                pluginInstanceId
            ),
            response
        );
    }
    void ExecuteStream(
        google::protobuf::RpcController* raw, const task_stream::v8::TaskStreamOpenRequest* request,
        task_stream::v8::TaskStreamOpenResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        std::string error;
        const auto metadata = protocol::v8::ReadStreamAuthorization(request->invocation(), 1024, error);
        if (!metadata) {
            raw->SetFailed("投影测试流输入无效");
            return;
        }
        TaskStreamContext context;
        context.requestId = metadata->requestId;
        context.selection = metadata->selection;
        context.outputSchema = descriptor.operations.front().output;
        context.pluginInstanceId = pluginInstanceId;
        context.inputBytes = metadata->inputBytes;
        context.maxInputBytes = 1024;
        context.maxResultBytes = metadata->maxResultBytes;
        context.deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(metadata->remainingTimeoutMs);
        const auto receipt = execution_contract::ExecutionReceipt{
            context.selection.release, context.selection.operation, pluginInstanceId
        };
        const auto outputSchema = context.outputSchema;
        const auto session = m_streams->Accept(
            *static_cast<brpc::Controller*>(raw), std::move(context),
            [this, metadata = *metadata, receipt, outputSchema](TaskRequest input, TaskDone finished) {
                auto bytes = std::move(input.input).TakeBytes(1024);
                if (auto* failure = std::get_if<payload::FileFailure>(&bytes)) {
                    finished(TaskOutcome::Failed(execution_contract::ExecutionCode::kInternal, failure->message));
                } else {
                    finished(TaskOutcome::Succeeded(
                        payload::Payload(outputSchema, std::get<std::string>(std::move(bytes))), {}, receipt
                    ));
                }
                TaskInvocationClient(m_controlEndpoint, BindTaskControlRpc(), instanceId)
                    .Report(
                        {metadata.binding.taskId, execution_contract::ExecutionPhase::kDrained, {}, {}, {}},
                        metadata.binding.controlInstanceId
                    );
            }
        );
        response->set_protocol_version(8);
        response->set_accepted(bool(session));
    }
    bool Register(int controlPort)
    {
        m_controlEndpoint = "127.0.0.1:" + std::to_string(controlPort);
        brpc::Channel channel;
        brpc::ChannelOptions options;
        options.timeout_ms = 1000;
        options.max_retry = 0;
        if (channel.Init(("127.0.0.1:" + std::to_string(controlPort)).c_str(), &options) != 0) {
            return false;
        }
        node::v8::NodeControlService_Stub stub(&channel);
        node::v8::RegisterWorkerRequest request;
        request.set_protocol_version(8);
        request.set_endpoint(Endpoint());
        request.set_instance_id(instanceId);
        request.set_capacity(1);
        node::v8::RegisterWorkerResponse response;
        brpc::Controller controller;
        stub.RegisterWorker(&controller, &request, &response, nullptr);
        if (controller.Failed() || !response.success()) {
            return false;
        }
        node::v8::ReportPluginsRequest report;
        report.set_protocol_version(8);
        report.set_report_sequence(++reportSequence);
        report.set_endpoint(Endpoint());
        report.set_instance_id(instanceId);
        protocol::v8::WriteInstanceAdvertisement(
            PluginInstanceAdvertisement{
                pluginInstanceId, Endpoint(), "投影测试插件", dcp::test::AdvertisePublication(descriptor)
            },
            report.add_plugins()
        );
        node::v8::ReportPluginsResponse reportResponse;
        brpc::Controller reportController;
        stub.ReportPlugins(&reportController, &report, &reportResponse, nullptr);
        return !reportController.Failed() && reportResponse.success();
    }
    std::uint64_t reportSequence = 0;
    std::chrono::milliseconds probeDelay{0};
    PluginDefinition descriptor = test::MakeJobDescriptor();
    std::string instanceId = GenerateUuidV4();
    std::string pluginInstanceId = GenerateUuidV4();

private:
    std::filesystem::path m_directory;
    std::unique_ptr<TaskStream> m_streams;
    std::string m_controlEndpoint;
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
        m_options.results.minFreeBytes = 0;
        m_options.jobs.resultRetention = 1s;
        m_master = std::make_unique<PlatformApp>(m_options);
    }
    void TearDown() override
    {
        m_master.reset();
        std::filesystem::remove_all(m_directory);
    }
    PlatformOptions m_options;
    std::filesystem::path m_directory;
    std::unique_ptr<PlatformApp> m_master;
};
TEST_F(PlatformEndToEndTest, RuntimeProjectionTracksExactReleaseAndRejectsSecondOwner)
{
    ASSERT_TRUE(m_master->Start());
    const auto db = m_options.projection.dbPath;
    EXPECT_EQ(Query(db, "SELECT ready FROM runtime_meta"), "1");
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
        "SELECT w.status || '|' || w.worker_instance_id || '|' || p.plugin_id || '|' || p.package_digest "
        "FROM worker_runtime w JOIN plugin_runtime p ON p.worker_endpoint = w.worker_endpoint";
    const auto expectedProjection = "ONLINE|" + worker.instanceId + "|test.binary|" + std::string(64, 'a');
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
    httplib::Client client("127.0.0.1", m_options.httpPort);
    const auto directory = client.Get("/api/dcp/v3/plugins");
    ASSERT_TRUE(directory);
    EXPECT_EQ(directory->status, 200);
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
TEST_F(PlatformEndToEndTest, MasterRestartDoesNotPretendToRecoverOldJobMetadata)
{
    ASSERT_TRUE(m_master->Start());
    ProjectionWorker worker;
    ASSERT_TRUE(worker.Start());
    ASSERT_TRUE(worker.Register(net::ParseEndpoint("测试控制节点", m_options.rpcEndpoint).port));
    httplib::Client client("127.0.0.1", m_options.httpPort);
    const httplib::Headers headers{{"DCP-Plugin-Version", "1.0"},     {"DCP-Package-Digest", std::string(64, 'a')},
                                   {"DCP-Operation", "binary.copy"},  {"DCP-Input-Schema", "binary.input"},
                                   {"DCP-Input-Schema-Version", "1"}, {"DCP-Request-Id", "restart-request"},
                                   {"DCP-Timeout-Ms", "2000"},        {"DCP-Max-Result-Bytes", "1024"}};
    const auto submit = client.Post("/api/dcp/v3/plugins/test.binary/jobs", headers, "bytes", "application/x-protobuf");
    ASSERT_TRUE(submit);
    ASSERT_EQ(submit->status, 202);
    const auto admitted = Json::parse(submit->body);
    const auto url = admitted.at("status_url").get<std::string>();
    bool succeeded = false;
    const auto deadline = std::chrono::steady_clock::now() + 2s;
    while (std::chrono::steady_clock::now() < deadline) {
        const auto response = client.Get(url);
        if (response && response->status == 200 && Json::parse(response->body).at("state") == "succeeded") {
            succeeded = true;
            break;
        }
        std::this_thread::sleep_for(2ms);
    }
    ASSERT_TRUE(succeeded);
    const auto result = client.Get(admitted.at("result_url").get<std::string>());
    ASSERT_TRUE(result);
    EXPECT_EQ(result->body, "bytes");
    m_master->Stop();
    ASSERT_TRUE(m_master->Start());
    const auto old = client.Get(url);
    ASSERT_TRUE(old);
    EXPECT_EQ(old->status, 404);
    const auto oldResult = client.Get(admitted.at("result_url").get<std::string>());
    ASSERT_TRUE(oldResult);
    EXPECT_EQ(oldResult->status, 404);
    EXPECT_TRUE(worker.Register(net::ParseEndpoint("测试控制节点", m_options.rpcEndpoint).port));
}
}  // namespace
}  // namespace dcp
