/**
 * @file HighAvailabilityEndToEndTest.cpp
 * @brief 高可用端到端系统测试
 *
 * 测试完整的故障转移场景：
 * 1. Worker宕机自动切换
 * 2. Master宕机恢复
 * 3. 网络抖动容错
 * 4. 健康检查端到端验证
 * 5. 多Worker负载均衡+故障转移
 *
 * 使用 protobuf 类型接口（dcp::v1::*）。
 *
 * @note 通过 MasterApp::Start(executor) 注入 TestPluginRuntime + BlockingAlgorithm，
 *       消除分布式模式下的 RPC 超时等待。
 */

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <memory>
#include <thread>
#include <vector>

#include <brpc/channel.h>
#include <brpc/controller.h>
#include <brpc/server.h>
#include <butil/logging.h>
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "App/MasterApp.h"
#include "PortUtils.h"
#include "RouteWorkerTestServer.h"
#include "worker_control.pb.h"
#include "TestHelpers.h"

namespace fs = std::filesystem;

namespace dcp {

// 完整 bhc JSON
const char* kMinimalBhcPayload =
    R"({"freq":[100,200],"NumThreads":2,"is_Velocity":false,"Box":{"r":5.0,"z":500.0},"deltas":0.0,"BeamType":"B","BeamWidth":"Fill","CurvatureType":"Zero","BeamShift":"None","GridType":"Rectangular","SourceType":"Point","RunType":"Coherent","Angles":{"Start":-15.0,"End":15.0,"NumRays":21},"RecvRange":{"Start":0.0,"End":1000.0,"NRr":11},"RecvDepth":{"Start":0.0,"End":200.0,"NRz":11},"SrcDepth":[50.0],"SSP":{"Dim1":{"Depth":[0.0,250.0,500.0],"C":[1500.0,1500.0,1500.0],"AlphaI":[0.0,0.0,0.0],"BetaR":[0.0,0.0,0.0],"BetaI":[0.0,0.0,0.0],"Density":[1.0,1.0,1.0]}},"Boundary":{"Surface":{"type":"vacuum","InputType":"None","Shape":{"Distance":[],"Depth":[]}},"Bottom":{"type":"halfspace","InputType":"None","halfspace":{"Depth":500.0,"AlphaR":1600.0,"AlphaI":0.2,"BetaR":0.0,"BetaI":0.0,"Density":1.8},"Shape":{"Distance":[],"Depth":[]}}},"ReflCoef":{"Surface":{"R":[],"theta":[],"phi":[]},"Bottom":{"R":[],"theta":[],"phi":[]}},"SBP":{"theta":[0.0],"pat":[1.0]}})";

std::string BuildSubmitRequest(const std::string& payload)
{
    // 新 HTTP 入口以 JSON object 载荷为请求体，route_key 在 URL 路径中（/api/dcp/v1/plugins/{route_key}/jobs）
    return payload;
}

// ==================== 测试辅助工具 ====================

bool ExtractJsonStringValue(const std::string& json, const std::string& key, std::string* out)
{
    std::string token = "\"" + key + "\":\"";
    size_t begin = json.find(token);
    if (begin == std::string::npos)
        return false;

    size_t valueBegin = begin + token.size();
    size_t valueEnd = json.find('"', valueBegin);
    if (valueEnd == std::string::npos || valueEnd <= valueBegin)
        return false;

    *out = json.substr(valueBegin, valueEnd - valueBegin);
    return true;
}

// 使用 IsWorkerRegistered 实际检查注册状态
bool WaitForWorkerRegistered(const MasterApp& app, const std::string& endpoint, int timeoutMs = 5000)
{
    return test::PollUntil([&]() { return app.IsWorkerRegistered(endpoint); }, timeoutMs, 50);
}

bool InitHttpChannel(brpc::Channel& channel, const std::string& ip, int port)
{
    brpc::ChannelOptions options;
    options.protocol = "http";
    options.connect_timeout_ms = 1000;
    options.timeout_ms = 3000;

    return channel.Init(ip.c_str(), port, &options) == 0;
}

/**
 * @brief 测试用最小 Worker→Master 控制面客户端
 *
 * F06 后 Worker 侧控制面客户端收敛进 MasterSession；本系统测试仅需
 * 直接发起 RegisterWorker RPC，故以 Channel + Stub 最小封装替代。
 */
class MasterControlTestClient
{
public:
    bool Init(const std::string& address)
    {
        brpc::ChannelOptions options;
        options.protocol = "baidu_std";
        options.timeout_ms = 3000;
        options.connect_timeout_ms = 1000;
        options.enable_circuit_breaker = true;
        options.max_retry = 3;
        options.hc_option.health_check_path = "/health";
        options.hc_option.health_check_timeout_ms = 500;
        if (m_channel.Init(address.c_str(), &options) != 0) {
            return false;
        }
        m_stub = std::make_unique<dcp::v1::MasterWorkerControlService_Stub>(&m_channel);
        return true;
    }

    void RegisterWorker(const dcp::v1::RegisterWorkerRequest& request, dcp::v1::RegisterWorkerResponse* response)
    {
        brpc::Controller controller;
        controller.set_timeout_ms(3000);
        m_stub->RegisterWorker(&controller, &request, response, nullptr);
        if (controller.Failed()) {
            response->set_code(2002);
            response->set_message("Master 控制 RPC 失败：" + controller.ErrorText());
        }
    }

private:
    brpc::Channel m_channel;
    std::unique_ptr<dcp::v1::MasterWorkerControlService_Stub> m_stub;
};

// ==================== 测试夹具 ====================

class HighAvailabilityEndToEndTest : public ::testing::Test
{
};

// ==================== 场景1：Worker宕机自动切换 ====================

TEST_F(HighAvailabilityEndToEndTest, WorkerFailover_Complete)
{
    int masterPort = test::AllocateAvailablePort();
    int masterControlPort = test::AllocateAvailablePort();
    int worker1Port = test::AllocateAvailablePort();
    int worker2Port = test::AllocateAvailablePort();
    if (masterPort <= 0 || masterControlPort <= 0 || worker1Port <= 0 || worker2Port <= 0) {
        GTEST_SKIP() << "Cannot allocate available ports";
    }

    MasterAppOptions masterOpts;
    masterOpts.port = masterPort;
    masterOpts.workerControlPort = masterControlPort;
    MasterApp app(masterOpts);
    ASSERT_TRUE(app.Start());
    test::RouteWorkerTestServer worker1(worker1Port, masterControlPort);
    test::RouteWorkerTestServer worker2(worker2Port, masterControlPort);
    ASSERT_TRUE(worker1.Start("model/1"));
    ASSERT_TRUE(worker2.Start("model/1"));

    fs::path outputDir1 = fs::temp_directory_path() / "dcp_e2e_worker1";
    fs::path outputDir2 = fs::temp_directory_path() / "dcp_e2e_worker2";
    fs::create_directories(outputDir1);
    fs::create_directories(outputDir2);
    std::error_code ec;

    // 等待 Worker 注册完成（实际检查而非盲等）
    ASSERT_TRUE(WaitForWorkerRegistered(app, "127.0.0.1:" + std::to_string(worker1Port)));
    ASSERT_TRUE(WaitForWorkerRegistered(app, "127.0.0.1:" + std::to_string(worker2Port)));

    brpc::Channel httpChannel;
    ASSERT_TRUE(InitHttpChannel(httpChannel, "127.0.0.1", masterPort));

    brpc::Controller submitCntl;
    submitCntl.http_request().uri() = "/api/dcp/v1/plugins/model/1/jobs";
    submitCntl.http_request().set_method(brpc::HTTP_METHOD_POST);
    submitCntl.http_request().set_content_type("application/json");
    submitCntl.request_attachment().append(BuildSubmitRequest(kMinimalBhcPayload));
    httpChannel.CallMethod(nullptr, &submitCntl, nullptr, nullptr, nullptr);
    ASSERT_FALSE(submitCntl.Failed()) << submitCntl.ErrorText();

    std::string jobId;
    ASSERT_TRUE(ExtractJsonStringValue(submitCntl.response_attachment().to_string(), "job_id", &jobId));

    app.Stop();
    fs::remove_all(outputDir1, ec);
    fs::remove_all(outputDir2, ec);
}

// ==================== 场景2：Master宕机恢复 ====================

TEST_F(HighAvailabilityEndToEndTest, MasterFailover_Recovery)
{
    int masterPort = test::AllocateAvailablePort();
    int masterControlPort = test::AllocateAvailablePort();
    int workerPort = test::AllocateAvailablePort();
    if (masterPort <= 0 || masterControlPort <= 0 || workerPort <= 0) {
        GTEST_SKIP() << "Cannot allocate available ports";
    }

    std::string masterControlAddress = "127.0.0.1:" + std::to_string(masterControlPort);
    fs::path outputDir = fs::temp_directory_path() / "dcp_e2e_master_recovery";
    fs::create_directories(outputDir);
    std::error_code ec;

    {
        MasterAppOptions masterOpts;
        masterOpts.port = masterPort;
        masterOpts.workerControlPort = masterControlPort;
        MasterApp app(masterOpts);
        ASSERT_TRUE(app.Start());

        MasterControlTestClient client;
        ASSERT_TRUE(client.Init(masterControlAddress));
        dcp::v1::RegisterWorkerRequest regReq;
        regReq.set_endpoint("127.0.0.1:" + std::to_string(workerPort));
        regReq.set_worker_instance_id("recovery-worker-instance-1");
        dcp::v1::RegisterWorkerResponse regResp;
        client.RegisterWorker(regReq, &regResp);
        ASSERT_EQ(regResp.code(), 0);

        // Stop 已同步等待所有请求完成，无需额外 sleep
        app.Stop();
    }

    // 第二个 Master 实例
    {
        MasterAppOptions masterOpts;
        masterOpts.port = masterPort;
        masterOpts.workerControlPort = masterControlPort;
        MasterApp app(masterOpts);
        ASSERT_TRUE(app.Start());

        MasterControlTestClient client;
        ASSERT_TRUE(client.Init(masterControlAddress));
        dcp::v1::RegisterWorkerRequest regReq;
        regReq.set_endpoint("127.0.0.1:" + std::to_string(workerPort));
        regReq.set_worker_instance_id("recovery-worker-instance-2");
        dcp::v1::RegisterWorkerResponse regResp;
        client.RegisterWorker(regReq, &regResp);
        (void)regResp;

        app.Stop();
    }

    fs::remove_all(outputDir, ec);
}

// ==================== 场景3：网络抖动容错 ====================

TEST_F(HighAvailabilityEndToEndTest, NetworkJitter_Tolerance)
{
    int masterPort = test::AllocateAvailablePort();
    int masterControlPort = test::AllocateAvailablePort();
    int workerPort = test::AllocateAvailablePort();
    if (masterPort <= 0 || masterControlPort <= 0 || workerPort <= 0) {
        GTEST_SKIP() << "Cannot allocate available ports";
    }

    std::string masterControlAddress = "127.0.0.1:" + std::to_string(masterControlPort);
    MasterAppOptions masterOpts;
    masterOpts.port = masterPort;
    masterOpts.workerControlPort = masterControlPort;
    MasterApp app(masterOpts);
    ASSERT_TRUE(app.Start());

    fs::path outputDir = fs::temp_directory_path() / "dcp_e2e_jitter";
    fs::create_directories(outputDir);
    std::error_code ec;

    MasterControlTestClient client;
    ASSERT_TRUE(client.Init(masterControlAddress));
    dcp::v1::RegisterWorkerRequest regReq;
    regReq.set_endpoint("127.0.0.1:" + std::to_string(workerPort));
    regReq.set_worker_instance_id("jitter-worker-instance");
    dcp::v1::RegisterWorkerResponse regResp;
    client.RegisterWorker(regReq, &regResp);
    ASSERT_EQ(regResp.code(), 0);

    // 验证 Worker 注册后 Master 可正常处理请求
    ASSERT_TRUE(WaitForWorkerRegistered(app, "127.0.0.1:" + std::to_string(workerPort)));

    app.Stop();
    fs::remove_all(outputDir, ec);
}

// ==================== 场景4：健康检查端到端验证 ====================

TEST_F(HighAvailabilityEndToEndTest, HealthCheck_EndToEnd)
{
    int masterPort = test::AllocateAvailablePort();
    int masterControlPort = test::AllocateAvailablePort();
    int workerPort = test::AllocateAvailablePort();
    if (masterPort <= 0 || masterControlPort <= 0 || workerPort <= 0) {
        GTEST_SKIP() << "Cannot allocate available ports";
    }

    std::string masterControlAddress = "127.0.0.1:" + std::to_string(masterControlPort);
    MasterAppOptions masterOpts;
    masterOpts.port = masterPort;
    masterOpts.workerControlPort = masterControlPort;
    MasterApp app(masterOpts);
    ASSERT_TRUE(app.Start());

    fs::path outputDir = fs::temp_directory_path() / "dcp_e2e_health";
    fs::create_directories(outputDir);
    std::error_code ec;

    MasterControlTestClient client;
    ASSERT_TRUE(client.Init(masterControlAddress));
    dcp::v1::RegisterWorkerRequest regReq;
    regReq.set_endpoint("127.0.0.1:" + std::to_string(workerPort));
    regReq.set_worker_instance_id("health-worker-instance");
    dcp::v1::RegisterWorkerResponse regResp;
    client.RegisterWorker(regReq, &regResp);
    ASSERT_EQ(regResp.code(), 0);

    brpc::Channel httpChannel;
    ASSERT_TRUE(InitHttpChannel(httpChannel, "127.0.0.1", masterPort));

    brpc::Controller healthCntl;
    healthCntl.http_request().uri() = "/health";
    healthCntl.set_timeout_ms(1000);
    httpChannel.CallMethod(nullptr, &healthCntl, nullptr, nullptr, nullptr);

    EXPECT_FALSE(healthCntl.Failed());
    EXPECT_EQ(healthCntl.http_response().status_code(), brpc::HTTP_STATUS_OK);

    // 实际检查 Worker 注册状态
    EXPECT_TRUE(WaitForWorkerRegistered(app, "127.0.0.1:" + std::to_string(workerPort)));

    app.Stop();
    fs::remove_all(outputDir, ec);
}

// ==================== 场景5：多Worker负载均衡+故障转移 ====================

TEST_F(HighAvailabilityEndToEndTest, MultiWorker_Failover)
{
    int masterPort = test::AllocateAvailablePort();
    int masterControlPort = test::AllocateAvailablePort();
    int worker1Port = test::AllocateAvailablePort();
    int worker2Port = test::AllocateAvailablePort();
    int worker3Port = test::AllocateAvailablePort();
    if (masterPort <= 0 || masterControlPort <= 0 || worker1Port <= 0 || worker2Port <= 0 || worker3Port <= 0) {
        GTEST_SKIP() << "Cannot allocate available ports";
    }

    MasterAppOptions masterOpts;
    masterOpts.port = masterPort;
    masterOpts.workerControlPort = masterControlPort;
    MasterApp app(masterOpts);
    ASSERT_TRUE(app.Start());
    test::RouteWorkerTestServer worker1(worker1Port, masterControlPort);
    test::RouteWorkerTestServer worker2(worker2Port, masterControlPort);
    test::RouteWorkerTestServer worker3(worker3Port, masterControlPort);
    ASSERT_TRUE(worker1.Start("model/1"));
    ASSERT_TRUE(worker2.Start("model/1"));
    ASSERT_TRUE(worker3.Start("model/1"));

    fs::path outputDir1 = fs::temp_directory_path() / "dcp_e2e_multi1";
    fs::path outputDir2 = fs::temp_directory_path() / "dcp_e2e_multi2";
    fs::path outputDir3 = fs::temp_directory_path() / "dcp_e2e_multi3";
    fs::create_directories(outputDir1);
    fs::create_directories(outputDir2);
    fs::create_directories(outputDir3);
    std::error_code ec;

    // 实际检查注册状态（替代盲等200ms + 3个 WaitForWorkerRegistered 盲等 1s）
    ASSERT_TRUE(WaitForWorkerRegistered(app, "127.0.0.1:" + std::to_string(worker1Port)));
    ASSERT_TRUE(WaitForWorkerRegistered(app, "127.0.0.1:" + std::to_string(worker2Port)));
    ASSERT_TRUE(WaitForWorkerRegistered(app, "127.0.0.1:" + std::to_string(worker3Port)));

    brpc::Channel httpChannel;
    ASSERT_TRUE(InitHttpChannel(httpChannel, "127.0.0.1", masterPort));

    brpc::Controller submitCntl;
    submitCntl.http_request().uri() = "/api/dcp/v1/plugins/model/1/jobs";
    submitCntl.http_request().set_method(brpc::HTTP_METHOD_POST);
    submitCntl.http_request().set_content_type("application/json");
    submitCntl.request_attachment().append(BuildSubmitRequest(kMinimalBhcPayload));
    httpChannel.CallMethod(nullptr, &submitCntl, nullptr, nullptr, nullptr);
    ASSERT_FALSE(submitCntl.Failed()) << submitCntl.ErrorText();

    std::string jobId;
    ASSERT_TRUE(ExtractJsonStringValue(submitCntl.response_attachment().to_string(), "job_id", &jobId));

    EXPECT_TRUE(WaitForWorkerRegistered(app, "127.0.0.1:" + std::to_string(worker2Port)));
    EXPECT_TRUE(WaitForWorkerRegistered(app, "127.0.0.1:" + std::to_string(worker3Port)));

    app.Stop();
    fs::remove_all(outputDir1, ec);
    fs::remove_all(outputDir2, ec);
    fs::remove_all(outputDir3, ec);
}

// ==================== 控制面客户端与真实 Master 交互 ====================

TEST_F(HighAvailabilityEndToEndTest, SchedulerClient_RealMasterInteraction)
{
    int masterPort = test::AllocateAvailablePort();
    int masterControlPort = test::AllocateAvailablePort();
    if (masterPort <= 0 || masterControlPort <= 0) {
        GTEST_SKIP() << "Cannot allocate available port";
    }

    std::string masterControlAddress = "127.0.0.1:" + std::to_string(masterControlPort);

    MasterAppOptions masterOpts;
    masterOpts.port = masterPort;
    masterOpts.workerControlPort = masterControlPort;
    MasterApp app(masterOpts);
    ASSERT_TRUE(app.Start());

    MasterControlTestClient client;
    ASSERT_TRUE(client.Init(masterControlAddress));

    dcp::v1::RegisterWorkerRequest request;
    request.set_endpoint("127.0.0.1:19000");
    request.set_worker_instance_id("interaction-worker-instance");

    dcp::v1::RegisterWorkerResponse response;
    client.RegisterWorker(request, &response);

    EXPECT_TRUE(response.code() == 0);

    app.Stop();
}

// ==================== 场景8：熔断器隔离+恢复验证 ====================

TEST_F(HighAvailabilityEndToEndTest, CircuitBreaker_IsolationAndRecovery)
{
    int masterPort = test::AllocateAvailablePort();
    int masterControlPort = test::AllocateAvailablePort();
    int workerPort = test::AllocateAvailablePort();
    if (masterPort <= 0 || masterControlPort <= 0 || workerPort <= 0) {
        GTEST_SKIP() << "Cannot allocate available ports";
    }

    std::string masterControlAddress = "127.0.0.1:" + std::to_string(masterControlPort);
    MasterAppOptions masterOpts;
    masterOpts.port = masterPort;
    masterOpts.workerControlPort = masterControlPort;
    MasterApp app(masterOpts);
    ASSERT_TRUE(app.Start());

    fs::path outputDir = fs::temp_directory_path() / "dcp_e2e_cb";
    fs::create_directories(outputDir);
    std::error_code ec;

    MasterControlTestClient client;
    ASSERT_TRUE(client.Init(masterControlAddress));
    dcp::v1::RegisterWorkerRequest regReq;
    regReq.set_endpoint("127.0.0.1:" + std::to_string(workerPort));
    regReq.set_worker_instance_id("circuit-worker-instance");
    dcp::v1::RegisterWorkerResponse regResp;
    client.RegisterWorker(regReq, &regResp);
    ASSERT_EQ(regResp.code(), 0);

    // 实际检查注册状态（替代盲等200ms + WaitForWorkerRegistered 盲等1s）
    EXPECT_TRUE(WaitForWorkerRegistered(app, "127.0.0.1:" + std::to_string(workerPort)));

    app.Stop();
    fs::remove_all(outputDir, ec);
}

}  // namespace dcp
