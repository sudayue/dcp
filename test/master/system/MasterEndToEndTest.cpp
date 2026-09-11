/**
 * @file MasterEndToEndTest.cpp
 * @brief Master 端到端系统测试
 *
 * 启动完整 MasterApp（北向 HTTP + 南向控制面），配合 RouteWorkerTestServer 桩 Worker，
 * 经真实 HTTP 请求验证：
 * - RuntimeDb 运维投影（ready / Worker / Plugin 状态与启停收敛）
 * - 启动失败回滚不发布 ready
 * - 异步作业提交 → 调度 → Worker 执行 → 终态查询的完整链路
 *
 * 与集成测试的区别：集成测试直接驱动内部组件，本文件启动完整进程级服务组合。
 */

#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <future>
#include <memory>
#include <string>
#include <thread>

#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <brpc/channel.h>
#include <brpc/controller.h>
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include <sqlite3.h>

#include "App/MasterApp.h"
#include "PortUtils.h"
#include "RouteWorkerTestServer.h"
#include "master_control_v2.pb.h"
#include "worker_execution_v2.pb.h"

namespace fs = std::filesystem;

namespace {

// 完整 bhc JSON
const char* kMinimalBhcPayload =
    R"({"freq":[100,200],"NumThreads":2,"is_Velocity":false,"Box":{"r":5.0,"z":500.0},"deltas":0.0,"BeamType":"B","BeamWidth":"Fill","CurvatureType":"Zero","BeamShift":"None","GridType":"Rectangular","SourceType":"Point","RunType":"Coherent","Angles":{"Start":-15.0,"End":15.0,"NumRays":21},"RecvRange":{"Start":0.0,"End":1000.0,"NRr":11},"RecvDepth":{"Start":0.0,"End":200.0,"NRz":11},"SrcDepth":[50.0],"SSP":{"Dim1":{"Depth":[0.0,250.0,500.0],"C":[1500.0,1500.0,1500.0],"AlphaI":[0.0,0.0,0.0],"BetaR":[0.0,0.0,0.0],"BetaI":[0.0,0.0,0.0],"Density":[1.0,1.0,1.0]}},"Boundary":{"Surface":{"type":"vacuum","InputType":"None","Shape":{"Distance":[],"Depth":[]}},"Bottom":{"type":"halfspace","InputType":"None","halfspace":{"Depth":500.0,"AlphaR":1600.0,"AlphaI":0.2,"BetaR":0.0,"BetaI":0.0,"Density":1.8},"Shape":{"Distance":[],"Depth":[]}}},"ReflCoef":{"Surface":{"R":[],"theta":[],"phi":[]},"Bottom":{"R":[],"theta":[],"phi":[]}},"SBP":{"theta":[0.0],"pat":[1.0]}})";

// 校验 ID 是否符合 UUID 格式：xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx (36 字符)
bool IsValidUuid(const std::string& id)
{
    if (id.size() != 36)
        return false;
    for (size_t i = 0; i < 36; ++i) {
        if (i == 8 || i == 13 || i == 18 || i == 23) {
            if (id[i] != '-')
                return false;
        } else {
            if (!std::isxdigit(static_cast<unsigned char>(id[i])))
                return false;
        }
    }
    return true;
}

std::int64_t QueryRuntimeInt(const fs::path& path, const std::string& sql)
{
    sqlite3* db = nullptr;
    if (sqlite3_open_v2(path.c_str(), &db, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK) {
        if (db != nullptr) {
            sqlite3_close(db);
        }
        return -1;
    }
    sqlite3_stmt* statement = nullptr;
    std::int64_t value = -1;
    if (sqlite3_prepare_v2(db, sql.c_str(), -1, &statement, nullptr) == SQLITE_OK &&
        sqlite3_step(statement) == SQLITE_ROW) {
        value = sqlite3_column_int64(statement, 0);
    }
    sqlite3_finalize(statement);
    sqlite3_close(db);
    return value;
}

std::string QueryRuntimeText(const fs::path& path, const std::string& sql)
{
    sqlite3* db = nullptr;
    if (sqlite3_open_v2(path.c_str(), &db, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK) {
        if (db != nullptr) {
            sqlite3_close(db);
        }
        return {};
    }
    sqlite3_stmt* statement = nullptr;
    std::string value;
    if (sqlite3_prepare_v2(db, sql.c_str(), -1, &statement, nullptr) == SQLITE_OK &&
        sqlite3_step(statement) == SQLITE_ROW) {
        const auto* raw = sqlite3_column_text(statement, 0);
        if (raw != nullptr) {
            value = reinterpret_cast<const char*>(raw);
        }
    }
    sqlite3_finalize(statement);
    sqlite3_close(db);
    return value;
}

class RuntimeProjectionWorker final : public dcp::worker::v2::WorkerExecutionV2Service
{
public:
    ~RuntimeProjectionWorker() override
    {
        m_server.Stop(0);
        m_server.Join();
    }

    bool Start(int port)
    {
        return m_server.AddService(this, brpc::SERVER_DOESNT_OWN_SERVICE) == 0 && m_server.Start(port, nullptr) == 0;
    }

    void WorkerProbe(google::protobuf::RpcController*, const dcp::worker::v2::WorkerProbeRequest*,
                     dcp::worker::v2::WorkerProbeResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard doneGuard(done);
        response->set_instance_id("runtime-worker-instance");
        response->set_capacity(4);
    }

    void Calculate(google::protobuf::RpcController*, const dcp::worker::v2::WorkerCalculateRequest*,
                   dcp::worker::v2::WorkerCalculateResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard doneGuard(done);
        response->set_success(false);
        response->set_message("该测试 Worker 不执行任务");
    }

private:
    brpc::Server m_server;
};

bool ReportRuntimeProjection(int controlPort, int workerPort)
{
    RuntimeProjectionWorker worker;
    if (!worker.Start(workerPort)) {
        return false;
    }
    const std::string endpoint = "127.0.0.1:" + std::to_string(workerPort);
    brpc::Channel channel;
    if (channel.Init("127.0.0.1", controlPort, nullptr) != 0) {
        return false;
    }
    dcp::master::v2::MasterControlService_Stub controlStub(&channel);
    dcp::master::v2::RegisterWorkerRequest registration;
    registration.set_endpoint(endpoint);
    registration.set_instance_id("runtime-worker-instance");
    registration.set_capacity(4);
    dcp::master::v2::RegisterWorkerResponse registrationResponse;
    brpc::Controller registrationController;
    controlStub.RegisterWorker(&registrationController, &registration, &registrationResponse, nullptr);
    if (registrationController.Failed() || !registrationResponse.success()) {
        return false;
    }

    dcp::master::v2::ReportPluginsRequest report;
    report.set_endpoint(endpoint);
    report.set_instance_id("runtime-worker-instance");
    auto* plugin = report.add_plugins();
    plugin->set_id(77);
    plugin->set_type(dcp::common::v2::Plugin::MODEL);
    plugin->set_subtype("acoustic");
    plugin->set_name("Bellhop 声场模型");

    dcp::master::v2::ReportPluginsResponse reportResponse;
    brpc::Controller reportController;
    controlStub.ReportPlugins(&reportController, &report, &reportResponse, nullptr);
    return !reportController.Failed() && reportResponse.success();
}

}  // namespace

// ==================== 测试夹具 ====================

class MasterEndToEndTest : public ::testing::Test
{
};

TEST_F(MasterEndToEndTest, RuntimeProjectionTracksReadyWorkerPluginAndStop)
{
    const int port = dcp::test::AllocateAvailablePort();
    const int controlPort = dcp::test::AllocateAvailablePort();
    if (port <= 0 || controlPort <= 0) {
        GTEST_SKIP() << "cannot allocate loopback port in current environment";
    }

    const fs::path dbPath = fs::temp_directory_path() / ("dcp_master_runtime_e2e_" + std::to_string(getpid()) + ".db");
    std::error_code error;
    fs::remove(dbPath, error);

    dcp::MasterAppOptions options;
    options.port = port;
    options.workerControlPort = controlPort;
    options.masterConfig.runtimeDb.dbPath = dbPath;
    dcp::MasterApp app(options);
    ASSERT_TRUE(app.Start());

    EXPECT_EQ(1, QueryRuntimeInt(dbPath, "SELECT ready FROM runtime_meta WHERE singleton=1"));
    EXPECT_EQ(getpid(), QueryRuntimeInt(dbPath, "SELECT owner_pid FROM runtime_meta WHERE singleton=1"));
    EXPECT_EQ("master", QueryRuntimeText(dbPath, "SELECT mode FROM runtime_meta WHERE singleton=1"));

    const int workerPort = dcp::test::AllocateAvailablePort();
    ASSERT_GT(workerPort, 0);
    ASSERT_TRUE(ReportRuntimeProjection(controlPort, workerPort));
    const std::string workerEndpoint = "127.0.0.1:" + std::to_string(workerPort);
    EXPECT_EQ("ONLINE", QueryRuntimeText(dbPath, "SELECT status FROM worker_runtime WHERE worker_endpoint='" +
                                                     workerEndpoint + "'"));
    EXPECT_EQ(1, QueryRuntimeInt(dbPath, "SELECT COUNT(*) FROM plugin_runtime WHERE worker_endpoint='" +
                                             workerEndpoint + "' AND type='model' AND subtype='acoustic' AND id=77"));
    EXPECT_EQ("Bellhop 声场模型", QueryRuntimeText(dbPath, "SELECT name FROM plugin_runtime WHERE id=77"));
    EXPECT_EQ(0, QueryRuntimeInt(dbPath,
                                 "SELECT COUNT(*) FROM pragma_table_info('plugin_runtime') WHERE name IN "
                                 "('process_id', 'status', 'rpc_endpoint')"));

    // 同配置和不同端口共享投影路径都必须在写入前拒绝第二个 owner。
    {
        dcp::MasterApp duplicate(options);
        EXPECT_FALSE(duplicate.Start());
    }
    auto otherOptions = options;
    otherOptions.port = dcp::test::AllocateAvailablePort();
    otherOptions.workerControlPort = dcp::test::AllocateAvailablePort();
    {
        dcp::MasterApp contender(otherOptions);
        EXPECT_FALSE(contender.Start());
    }
    EXPECT_EQ(1, QueryRuntimeInt(dbPath, "SELECT ready FROM runtime_meta"));
    EXPECT_EQ(getpid(), QueryRuntimeInt(dbPath, "SELECT owner_pid FROM runtime_meta"));
    EXPECT_EQ(1, QueryRuntimeInt(dbPath, "SELECT COUNT(*) FROM worker_runtime"));
    EXPECT_EQ(1, QueryRuntimeInt(dbPath, "SELECT COUNT(*) FROM plugin_runtime"));
    brpc::Channel http;
    brpc::ChannelOptions httpOptions;
    httpOptions.protocol = "http";
    ASSERT_EQ(0, http.Init("127.0.0.1", port, &httpOptions));
    brpc::Controller query;
    query.http_request().uri() = "/api/dcp/v1/plugins";
    query.http_request().set_method(brpc::HTTP_METHOD_GET);
    http.CallMethod(nullptr, &query, nullptr, nullptr, nullptr);
    EXPECT_FALSE(query.Failed());
    EXPECT_EQ(200, query.http_response().status_code());

    app.Stop();
    EXPECT_EQ(0, QueryRuntimeInt(dbPath, "SELECT ready FROM runtime_meta WHERE singleton=1"));
    fs::remove(dbPath, error);
}

TEST_F(MasterEndToEndTest, UnavailableProjectionAllowsMasterStartup)
{
    const auto parentFile = fs::temp_directory_path() / ("dcp_unavailable_projection_" + std::to_string(getpid()));
    std::ofstream(parentFile) << "非目录";
    dcp::MasterAppOptions options;
    options.port = dcp::test::AllocateAvailablePort();
    options.workerControlPort = dcp::test::AllocateAvailablePort();
    options.masterConfig.runtimeDb.dbPath = parentFile / "runtime.db";
    dcp::MasterApp app(options);
    EXPECT_TRUE(app.Start());
    app.Stop();
    fs::remove(parentFile);
}

TEST_F(MasterEndToEndTest, FailedStartLeavesRuntimeProjectionNotReady)
{
    const int port = dcp::test::AllocateAvailablePort();
    const int controlPort = dcp::test::AllocateAvailablePort();
    if (port <= 0 || controlPort <= 0) {
        GTEST_SKIP() << "cannot allocate loopback port in current environment";
    }

    const int blocker = ::socket(AF_INET, SOCK_STREAM, 0);
    ASSERT_GE(blocker, 0);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = htons(static_cast<std::uint16_t>(port));
    ASSERT_EQ(0, ::bind(blocker, reinterpret_cast<const sockaddr*>(&address), sizeof(address)));
    ASSERT_EQ(0, ::listen(blocker, 1));

    const fs::path dbPath =
        fs::temp_directory_path() / ("dcp_master_runtime_failed_" + std::to_string(getpid()) + ".db");
    std::error_code error;
    fs::remove(dbPath, error);

    dcp::MasterAppOptions options;
    options.port = port;
    options.workerControlPort = controlPort;
    options.masterConfig.runtimeDb.dbPath = dbPath;
    dcp::MasterApp app(options);
    EXPECT_FALSE(app.Start());
    EXPECT_EQ(0, QueryRuntimeInt(dbPath, "SELECT ready FROM runtime_meta WHERE singleton=1"));

    app.Stop();
    ::close(blocker);
    fs::remove(dbPath, error);
}

// ==================== HTTP 提交 + 查询流程测试 ====================

TEST_F(MasterEndToEndTest, Http_SubmitAndQuery_Job)
{
    const int port = dcp::test::AllocateAvailablePort();
    const int controlPort = dcp::test::AllocateAvailablePort();
    const int workerPort = dcp::test::AllocateAvailablePort();
    if (port <= 0 || controlPort <= 0 || workerPort <= 0) {
        GTEST_SKIP() << "cannot allocate loopback port in current environment";
    }

    dcp::MasterAppOptions masterOpts;
    masterOpts.port = port;
    masterOpts.workerControlPort = controlPort;
    dcp::MasterApp app(masterOpts);
    ASSERT_TRUE(app.Start());
    dcp::test::RouteWorkerTestServer worker(workerPort, controlPort);
    ASSERT_TRUE(worker.Start());

    // HTTP 提交作业
    brpc::Channel httpChannel;
    brpc::ChannelOptions httpOptions;
    httpOptions.protocol = "http";
    ASSERT_EQ(httpChannel.Init("127.0.0.1", port, &httpOptions), 0);

    brpc::Controller submitCntl;
    submitCntl.http_request().uri() = "/api/dcp/v1/plugins/model/1/jobs";
    submitCntl.http_request().set_method(brpc::HTTP_METHOD_POST);
    submitCntl.http_request().set_content_type("application/json");
    submitCntl.request_attachment().append(kMinimalBhcPayload);
    httpChannel.CallMethod(nullptr, &submitCntl, nullptr, nullptr, nullptr);
    ASSERT_FALSE(submitCntl.Failed()) << submitCntl.ErrorText();

    const auto submitBody = nlohmann::json::parse(submitCntl.response_attachment().to_string(), nullptr, false);
    ASSERT_TRUE(submitBody.is_object());
    ASSERT_TRUE(submitBody.contains("job_id"));
    const std::string jobId = submitBody.at("job_id").get<std::string>();
    ASSERT_TRUE(IsValidUuid(jobId));

    // 轮询查询直到终态：验证作业真实走完状态机，而非响应仅包含字段
    std::string terminalStatus;
    for (int attempt = 0; attempt < 500 && terminalStatus.empty(); ++attempt) {
        brpc::Controller queryCntl;
        queryCntl.http_request().uri() = "/api/dcp/v1/jobs/status?job_id=" + jobId;
        queryCntl.http_request().set_method(brpc::HTTP_METHOD_GET);
        httpChannel.CallMethod(nullptr, &queryCntl, nullptr, nullptr, nullptr);
        ASSERT_FALSE(queryCntl.Failed()) << queryCntl.ErrorText();

        const auto queryBody = nlohmann::json::parse(queryCntl.response_attachment().to_string(), nullptr, false);
        ASSERT_TRUE(queryBody.is_object());
        ASSERT_EQ(jobId, queryBody.value("job_id", ""));
        // 北向合同的状态为大写枚举（HttpGateway::InternalJobStateToString）
        const std::string status = queryBody.value("status", "");
        if (status == "SUCCESS" || status == "FAILED") {
            terminalStatus = status;
        } else {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    }
    // 桩 Worker 的 Calculate 固定返回成功，终态必须是 SUCCESS
    EXPECT_EQ("SUCCESS", terminalStatus);
    // 验证调度链路真实送达 Worker 且 route_key 正确
    EXPECT_EQ("model/1", worker.LastRouteKey());

    app.Stop();
}
