/**
 * @file MasterEndToEndTest.cpp
 * @brief Master 端到端系统测试
 *
 * 测试完整端到端流程，包括：
 * - HTTP 提交 + 作业调度
 * - Manual 策略系统测试
 *
 * 【系统测试边界说明】
 * 本测试专注于 HTTP API 端到端验证：
 * - 启动完整的 Master 服务（包括 HTTP 服务）
 * - 通过 brpc HTTP Channel 发送真实 HTTP 请求
 * - 验证从 HTTP 请求到响应的完整链路
 *
 * 与集成测试的区别：
 * - 集成测试（SchedulerWorkflowTest）直接调用内部 API，不启动服务
 * - 系统测试启动完整服务，通过 HTTP API 测试，模拟真实用户行为
 *
 * @note 任务执行使用 Push 模式：Master 主动推送任务给 Worker
 * @note 通过 MasterApp::Start(executor) 注入 TestPluginRuntime + BlockingAlgorithm，
 *       消除分布式模式下的 RPC 超时等待。
 */

#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <future>
#include <memory>
#include <string>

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
#include "worker_control.pb.h"
#include "worker_execution_v2.pb.h"

namespace fs = std::filesystem;

namespace {

// 完整 bhc JSON
const char* kMinimalBhcPayload =
    R"({"freq":[100,200],"NumThreads":2,"is_Velocity":false,"Box":{"r":5.0,"z":500.0},"deltas":0.0,"BeamType":"B","BeamWidth":"Fill","CurvatureType":"Zero","BeamShift":"None","GridType":"Rectangular","SourceType":"Point","RunType":"Coherent","Angles":{"Start":-15.0,"End":15.0,"NumRays":21},"RecvRange":{"Start":0.0,"End":1000.0,"NRr":11},"RecvDepth":{"Start":0.0,"End":200.0,"NRz":11},"SrcDepth":[50.0],"SSP":{"Dim1":{"Depth":[0.0,250.0,500.0],"C":[1500.0,1500.0,1500.0],"AlphaI":[0.0,0.0,0.0],"BetaR":[0.0,0.0,0.0],"BetaI":[0.0,0.0,0.0],"Density":[1.0,1.0,1.0]}},"Boundary":{"Surface":{"type":"vacuum","InputType":"None","Shape":{"Distance":[],"Depth":[]}},"Bottom":{"type":"halfspace","InputType":"None","halfspace":{"Depth":500.0,"AlphaR":1600.0,"AlphaI":0.2,"BetaR":0.0,"BetaI":0.0,"Density":1.8},"Shape":{"Distance":[],"Depth":[]}}},"ReflCoef":{"Surface":{"R":[],"theta":[],"phi":[]},"Bottom":{"R":[],"theta":[],"phi":[]}},"SBP":{"theta":[0.0],"pat":[1.0]}})";

std::string BuildSubmitRequest(const std::string& payload)
{
    // 新 HTTP 入口以 JSON object 载荷为请求体，route_key 在 URL 路径中（/api/dcp/v1/plugins/{route_key}/jobs）
    return payload;
}

// 从 JSON 字符串中提取 string 字段
bool ExtractJsonStringValue(const std::string& json, const std::string& key, std::string* out)
{
    const std::string token = "\"" + key + "\":\"";
    const std::size_t begin = json.find(token);
    if (begin == std::string::npos) {
        return false;
    }

    const std::size_t valueBegin = begin + token.size();
    const std::size_t valueEnd = json.find('\"', valueBegin);
    if (valueEnd == std::string::npos || valueEnd <= valueBegin) {
        return false;
    }

    *out = json.substr(valueBegin, valueEnd - valueBegin);
    return true;
}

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

bool ReportRuntimeSnapshot(int controlPort, int workerPort)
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

    dcp::v1::MasterWorkerControlService_Stub snapshotStub(&channel);

    dcp::v1::ReportWorkerSnapshotRequest snapshot;
    snapshot.set_endpoint(endpoint);
    snapshot.set_worker_instance_id("runtime-worker-instance");
    snapshot.set_revision(1);
    auto* plugin = snapshot.add_plugins();
    plugin->set_instance_id("runtime-plugin-instance");
    plugin->set_rpc_endpoint("127.0.0.1:19999");
    plugin->set_process_id(static_cast<std::int64_t>(getpid()));
    auto* descriptor = plugin->mutable_plugin_descriptor();
    descriptor->set_plugin_id(77);
    descriptor->set_type(dcp::v1::PLUGIN_TYPE_MODEL);
    descriptor->set_contract_digest("runtime-contract");
    descriptor->mutable_model()->set_algorithm("runtime-test");
    descriptor->mutable_model()->set_model_info_json("{}");

    dcp::v1::ReportWorkerSnapshotResponse snapshotResponse;
    brpc::Controller snapshotController;
    snapshotStub.ReportWorkerSnapshot(&snapshotController, &snapshot, &snapshotResponse, nullptr);
    return !snapshotController.Failed() && snapshotResponse.status().code() == dcp::v1::OPERATION_CODE_OK;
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
    ASSERT_TRUE(ReportRuntimeSnapshot(controlPort, workerPort));
    const std::string workerEndpoint = "127.0.0.1:" + std::to_string(workerPort);
    EXPECT_EQ("ONLINE", QueryRuntimeText(dbPath, "SELECT status FROM worker_runtime WHERE worker_endpoint='" +
                                                     workerEndpoint + "'"));
    EXPECT_EQ(getpid(), QueryRuntimeInt(dbPath, "SELECT process_id FROM plugin_runtime WHERE plugin_id=77"));
    EXPECT_EQ("RUNNING", QueryRuntimeText(dbPath, "SELECT status FROM plugin_runtime WHERE plugin_id=77"));

    app.Stop();
    EXPECT_EQ(0, QueryRuntimeInt(dbPath, "SELECT ready FROM runtime_meta WHERE singleton=1"));
    fs::remove(dbPath, error);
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
    submitCntl.request_attachment().append(BuildSubmitRequest(kMinimalBhcPayload));
    httpChannel.CallMethod(nullptr, &submitCntl, nullptr, nullptr, nullptr);
    ASSERT_FALSE(submitCntl.Failed()) << submitCntl.ErrorText();

    std::string jobId;
    ASSERT_TRUE(ExtractJsonStringValue(submitCntl.response_attachment().to_string(), "job_id", &jobId));
    ASSERT_FALSE(jobId.empty());
    ASSERT_TRUE(IsValidUuid(jobId));

    // HTTP 查询作业状态
    brpc::Controller queryCntl;
    queryCntl.http_request().uri() = "/api/dcp/v1/jobs/status?job_id=" + jobId;
    queryCntl.http_request().set_method(brpc::HTTP_METHOD_GET);
    httpChannel.CallMethod(nullptr, &queryCntl, nullptr, nullptr, nullptr);
    ASSERT_FALSE(queryCntl.Failed()) << queryCntl.ErrorText();

    const std::string queryBody = queryCntl.response_attachment().to_string();
    EXPECT_NE(queryBody.find("\"job_id\":\"" + jobId + "\""), std::string::npos);
    EXPECT_NE(queryBody.find("\"status\":\""), std::string::npos);

    app.Stop();
}

// ==================== 系统测试 ====================

TEST_F(MasterEndToEndTest, MultiStrategy_EndToEnd)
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

    brpc::Channel httpChannel;
    brpc::ChannelOptions httpOptions;
    httpOptions.protocol = "http";
    ASSERT_EQ(httpChannel.Init("127.0.0.1", port, &httpOptions), 0);

    // 创建临时输出目录
    fs::path outputDir = fs::temp_directory_path() / "dcp_e2e_multi_strategy";
    fs::create_directories(outputDir);
    std::error_code ec;

    // 提交作业
    brpc::Controller submitCntl;
    submitCntl.http_request().uri() = "/api/dcp/v1/plugins/model/1/jobs";
    submitCntl.http_request().set_method(brpc::HTTP_METHOD_POST);
    submitCntl.http_request().set_content_type("application/json");
    submitCntl.request_attachment().append(BuildSubmitRequest(kMinimalBhcPayload));

    httpChannel.CallMethod(nullptr, &submitCntl, nullptr, nullptr, nullptr);
    ASSERT_FALSE(submitCntl.Failed()) << submitCntl.ErrorText();

    std::string jobId;
    std::string submitBody = submitCntl.response_attachment().to_string();
    ASSERT_TRUE(ExtractJsonStringValue(submitBody, "job_id", &jobId));
    ASSERT_FALSE(jobId.empty());

    // 验证作业已创建
    brpc::Controller queryCntl;
    queryCntl.http_request().uri() = "/api/dcp/v1/jobs/status?job_id=" + jobId;
    queryCntl.http_request().set_method(brpc::HTTP_METHOD_GET);
    httpChannel.CallMethod(nullptr, &queryCntl, nullptr, nullptr, nullptr);

    ASSERT_FALSE(queryCntl.Failed());
    std::string queryBody = queryCntl.response_attachment().to_string();
    EXPECT_NE(queryBody.find("\"job_id\":\"" + jobId + "\""), std::string::npos);

    app.Stop();
    fs::remove_all(outputDir, ec);
}

// ==================== Manual 策略系统测试 ====================

TEST_F(MasterEndToEndTest, ManualStrategy_EndToEnd)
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

    brpc::Channel httpChannel;
    brpc::ChannelOptions httpOptions;
    httpOptions.protocol = "http";
    ASSERT_EQ(httpChannel.Init("127.0.0.1", port, &httpOptions), 0);

    // 创建临时输出目录
    fs::path outputDir = fs::temp_directory_path() / "dcp_e2e_manual";
    fs::create_directories(outputDir);
    std::error_code ec;

    // 提交手动策略作业
    brpc::Controller submitCntl;
    submitCntl.http_request().uri() = "/api/dcp/v1/plugins/model/1/jobs";
    submitCntl.http_request().set_method(brpc::HTTP_METHOD_POST);
    submitCntl.http_request().set_content_type("application/json");
    submitCntl.request_attachment().append(BuildSubmitRequest(kMinimalBhcPayload));

    httpChannel.CallMethod(nullptr, &submitCntl, nullptr, nullptr, nullptr);
    ASSERT_FALSE(submitCntl.Failed()) << submitCntl.ErrorText();

    std::string jobId;
    std::string submitBody = submitCntl.response_attachment().to_string();
    ASSERT_TRUE(ExtractJsonStringValue(submitBody, "job_id", &jobId));
    ASSERT_FALSE(jobId.empty());

    // 验证作业已创建
    brpc::Controller queryCntl;
    queryCntl.http_request().uri() = "/api/dcp/v1/jobs/status?job_id=" + jobId;
    queryCntl.http_request().set_method(brpc::HTTP_METHOD_GET);
    httpChannel.CallMethod(nullptr, &queryCntl, nullptr, nullptr, nullptr);

    ASSERT_FALSE(queryCntl.Failed());
    std::string queryBody = queryCntl.response_attachment().to_string();
    EXPECT_NE(queryBody.find("\"job_id\":\"" + jobId + "\""), std::string::npos);

    app.Stop();
    fs::remove_all(outputDir, ec);
}
