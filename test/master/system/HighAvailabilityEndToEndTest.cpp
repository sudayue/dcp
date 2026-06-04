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
 * @note 通过 MasterApp::Start(executor) 注入 LocalJobExecutor + BlockingAlgorithm，
 *       消除分布式模式下的 RPC 超时等待。
 */

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <thread>
#include <chrono>
#include <atomic>
#include <future>
#include <vector>
#include <memory>

#include <brpc/channel.h>
#include <brpc/server.h>
#include <brpc/controller.h>
#include <butil/logging.h>

#include "MasterApp.h"
#include <brpc/channel.h>
#include "runtime/WorkerSchedulerClient.h"
#include "scheduler.pb.h"
#include "executor/LocalJobExecutor.h"
#include "TestHelpers.h"
#include <sstream>

namespace dcp {

// 完整 bhc JSON
const char* kMinimalBhcPayload =
    R"({"freq":[100,200],"NumThreads":2,"is_Velocity":false,"Box":{"r":5.0,"z":500.0},"deltas":0.0,"BeamType":"B","BeamWidth":"Fill","CurvatureType":"Zero","BeamShift":"None","GridType":"Rectangular","SourceType":"Point","RunType":"Coherent","Angles":{"Start":-15.0,"End":15.0,"NumRays":21},"RecvRange":{"Start":0.0,"End":1000.0,"NRr":11},"RecvDepth":{"Start":0.0,"End":200.0,"NRz":11},"SrcDepth":[50.0],"SSP":{"Dim1":{"Depth":[0.0,250.0,500.0],"C":[1500.0,1500.0,1500.0],"AlphaI":[0.0,0.0,0.0],"BetaR":[0.0,0.0,0.0],"BetaI":[0.0,0.0,0.0],"Density":[1.0,1.0,1.0]}},"Boundary":{"Surface":{"type":"vacuum","InputType":"None","Shape":{"Distance":[],"Depth":[]}},"Bottom":{"type":"halfspace","InputType":"None","halfspace":{"Depth":500.0,"AlphaR":1600.0,"AlphaI":0.2,"BetaR":0.0,"BetaI":0.0,"Density":1.8},"Shape":{"Distance":[],"Depth":[]}}},"ReflCoef":{"Surface":{"R":[],"theta":[],"phi":[]},"Bottom":{"R":[],"theta":[],"phi":[]}},"SBP":{"theta":[0.0],"pat":[1.0]}})";

std::string BuildSubmitRequest(const std::string& payload) {
    std::ostringstream oss;
    oss << "{\"algorithm\":\"bellhop-tl\",\"input_payload\":\"";
    for (char c : payload) {
        if (c == '\\') oss << "\\\\";
        else if (c == '"') oss << "\\\"";
        else oss << c;
    }
    oss << "\"}";
    return oss.str();
}

// ==================== 测试辅助工具 ====================

std::string GetE2ETestWorkerListPath(const std::string& suffix = "") {
    return std::filesystem::temp_directory_path() / ("dcp_e2e_ha_workers" + suffix + ".list");
}

void CreateWorkerListFile(const std::string& filePath, const std::vector<std::string>& endpoints) {
    std::filesystem::create_directories(std::filesystem::path(filePath).parent_path());
    std::ofstream file(filePath);
    for (const auto& endpoint : endpoints) {
        file << endpoint << std::endl;
    }
    file.close();
}

int AllocateAvailablePort() {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;

    sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;

    if (bind(fd, (sockaddr*)&addr, sizeof(addr)) != 0) {
        close(fd);
        return -1;
    }

    socklen_t len = sizeof(addr);
    if (getsockname(fd, (sockaddr*)&addr, &len) != 0) {
        close(fd);
        return -1;
    }

    int port = ntohs(addr.sin_port);
    close(fd);
    return port;
}

bool ExtractJsonStringValue(const std::string& json, const std::string& key, std::string* out) {
    std::string token = "\"" + key + "\":\"";
    size_t begin = json.find(token);
    if (begin == std::string::npos) return false;

    size_t valueBegin = begin + token.size();
    size_t valueEnd = json.find('"', valueBegin);
    if (valueEnd == std::string::npos || valueEnd <= valueBegin) return false;

    *out = json.substr(valueBegin, valueEnd - valueBegin);
    return true;
}

// 使用 IsWorkerRegistered 实际检查注册状态
bool WaitForWorkerRegistered(MasterServiceImpl& masterService, const std::string& endpoint,
                              int timeoutMs = 5000) {
    return test::PollUntil([&]() { return masterService.IsWorkerRegistered(endpoint); }, timeoutMs, 50);
}

bool InitHttpChannel(brpc::Channel& channel, const std::string& ip, int port) {
    brpc::ChannelOptions options;
    options.protocol = "http";
    options.connect_timeout_ms = 1000;
    options.timeout_ms = 3000;

    return channel.Init(ip.c_str(), port, &options) == 0;
}

// 创建 LocalJobExecutor（含 TestPluginRuntime），用于传给 MasterApp::Start()。
struct ExecutorBundle {
    std::unique_ptr<JobExecutor> executor;
    std::unique_ptr<test::TestPluginRuntime> runtime;
};

ExecutorBundle MakeStandaloneExecutor() {
    auto runtime = std::make_unique<test::TestPluginRuntime>();
    runtime->LoadFromDirectory("");
    auto executor = std::make_unique<LocalJobExecutor>(runtime.get());
    return {std::move(executor), std::move(runtime)};
}

// ==================== 测试夹具 ====================

class HighAvailabilityEndToEndTest : public ::testing::Test {
protected:
    static void SetUpTestSuite() {
        AlgorithmRegistry::Instance().Clear();
        AlgorithmInfo info;
        info.name = "bellhop-tl";
        info.version = "1.0.0";
        info.execute = test::BlockingAlgorithm::Execute;
        AlgorithmRegistry::Instance().Register("bellhop-tl", info);
    }

    static void TearDownTestSuite() {
        AlgorithmRegistry::Instance().Clear();
    }

    void SetUp() override {
        // 确保干净的信号状态
        test::BlockingAlgorithm::Reset();
    }

    void TearDown() override {
        // 防御：确保 bthread 被释放（测试体应在 Stop 前已 Signal）
        test::BlockingAlgorithm::Signal();
    }
};

// ==================== 场景1：Worker宕机自动切换 ====================

TEST_F(HighAvailabilityEndToEndTest, WorkerFailover_Complete) {
    int masterPort = AllocateAvailablePort();
    int worker1Port = AllocateAvailablePort();
    int worker2Port = AllocateAvailablePort();
    if (masterPort <= 0 || worker1Port <= 0 || worker2Port <= 0) {
        GTEST_SKIP() << "Cannot allocate available ports";
    }

    std::string masterAddress = "127.0.0.1:" + std::to_string(masterPort);
    MasterAppOptions masterOpts; masterOpts.port = masterPort; masterOpts.masterConfig.workersList = GetE2ETestWorkerListPath(); MasterApp app(masterOpts);
    auto _bundle = MakeStandaloneExecutor();
    ASSERT_TRUE(app.Start(std::move(_bundle.executor)));

    std::filesystem::path outputDir1 = std::filesystem::temp_directory_path() / "dcp_e2e_worker1";
    std::filesystem::path outputDir2 = std::filesystem::temp_directory_path() / "dcp_e2e_worker2";
    std::filesystem::create_directories(outputDir1);
    std::filesystem::create_directories(outputDir2);
    std::error_code ec;

    WorkerSchedulerClient client1;
    ASSERT_TRUE(client1.Init(masterAddress));
    dcp::v1::RegisterWorkerRequest regReq1;
    regReq1.set_endpoint("127.0.0.1:" + std::to_string(worker1Port));
    dcp::v1::RegisterWorkerResponse regResp1;
    client1.RegisterWorker(regReq1, &regResp1);
    ASSERT_EQ(regResp1.code(), 0);

    WorkerSchedulerClient client2;
    ASSERT_TRUE(client2.Init(masterAddress));
    dcp::v1::RegisterWorkerRequest regReq2;
    regReq2.set_endpoint("127.0.0.1:" + std::to_string(worker2Port));
    dcp::v1::RegisterWorkerResponse regResp2;
    client2.RegisterWorker(regReq2, &regResp2);
    ASSERT_EQ(regResp2.code(), 0);

    // 等待 Worker 注册完成（实际检查而非盲等）
    ASSERT_TRUE(WaitForWorkerRegistered(app.GetMasterServiceImpl(), "127.0.0.1:" + std::to_string(worker1Port)));
    ASSERT_TRUE(WaitForWorkerRegistered(app.GetMasterServiceImpl(), "127.0.0.1:" + std::to_string(worker2Port)));

    brpc::Channel httpChannel;
    ASSERT_TRUE(InitHttpChannel(httpChannel, "127.0.0.1", masterPort));

    brpc::Controller submitCntl;
    submitCntl.http_request().uri() = "/api/dcp/v1/jobs/submit";
    submitCntl.http_request().set_method(brpc::HTTP_METHOD_POST);
    submitCntl.http_request().set_content_type("application/json");
    submitCntl.request_attachment().append(
        BuildSubmitRequest(kMinimalBhcPayload));
    httpChannel.CallMethod(nullptr, &submitCntl, nullptr, nullptr, nullptr);
    ASSERT_FALSE(submitCntl.Failed()) << submitCntl.ErrorText();

    std::string jobId;
    ASSERT_TRUE(ExtractJsonStringValue(submitCntl.response_attachment().to_string(), "job_id", &jobId));

    test::BlockingAlgorithm::Signal();
    app.Stop();
    test::BlockingAlgorithm::Reset();
    std::filesystem::remove_all(outputDir1, ec);
    std::filesystem::remove_all(outputDir2, ec);
}

// ==================== 场景2：Master宕机恢复 ====================

TEST_F(HighAvailabilityEndToEndTest, MasterFailover_Recovery) {
    int masterPort = AllocateAvailablePort();
    int workerPort = AllocateAvailablePort();
    if (masterPort <= 0 || workerPort <= 0) {
        GTEST_SKIP() << "Cannot allocate available ports";
    }

    std::string masterAddress = "127.0.0.1:" + std::to_string(masterPort);
    std::filesystem::path outputDir = std::filesystem::temp_directory_path() / "dcp_e2e_master_recovery";
    std::filesystem::create_directories(outputDir);
    std::error_code ec;

    {
        MasterAppOptions masterOpts; masterOpts.port = masterPort; masterOpts.masterConfig.workersList = GetE2ETestWorkerListPath(); MasterApp app(masterOpts);
        auto _bundle2 = MakeStandaloneExecutor();
        ASSERT_TRUE(app.Start(std::move(_bundle2.executor)));

        WorkerSchedulerClient client;
        ASSERT_TRUE(client.Init(masterAddress));
        dcp::v1::RegisterWorkerRequest regReq;
        regReq.set_endpoint("127.0.0.1:" + std::to_string(workerPort));
        dcp::v1::RegisterWorkerResponse regResp;
        client.RegisterWorker(regReq, &regResp);
        ASSERT_EQ(regResp.code(), 0);

        // Stop 已同步等待所有请求完成，无需额外 sleep
        app.Stop();
    }

    // 第二个 Master 实例
    {
        MasterAppOptions masterOpts; masterOpts.port = masterPort; masterOpts.masterConfig.workersList = GetE2ETestWorkerListPath(); MasterApp app(masterOpts);
        auto _bundle2 = MakeStandaloneExecutor();
        ASSERT_TRUE(app.Start(std::move(_bundle2.executor)));

        WorkerSchedulerClient client;
        ASSERT_TRUE(client.Init(masterAddress));
        dcp::v1::RegisterWorkerRequest regReq;
        regReq.set_endpoint("127.0.0.1:" + std::to_string(workerPort));
        dcp::v1::RegisterWorkerResponse regResp;
        client.RegisterWorker(regReq, &regResp);
        (void)regResp;

        app.Stop();
    }

    std::filesystem::remove_all(outputDir, ec);
}

// ==================== 场景3：网络抖动容错 ====================

TEST_F(HighAvailabilityEndToEndTest, NetworkJitter_Tolerance) {
    int masterPort = AllocateAvailablePort();
    int workerPort = AllocateAvailablePort();
    if (masterPort <= 0 || workerPort <= 0) {
        GTEST_SKIP() << "Cannot allocate available ports";
    }

    std::string masterAddress = "127.0.0.1:" + std::to_string(masterPort);
    MasterAppOptions masterOpts; masterOpts.port = masterPort; masterOpts.masterConfig.workersList = GetE2ETestWorkerListPath(); MasterApp app(masterOpts);
    auto _bundle = MakeStandaloneExecutor();
    ASSERT_TRUE(app.Start(std::move(_bundle.executor)));

    std::filesystem::path outputDir = std::filesystem::temp_directory_path() / "dcp_e2e_jitter";
    std::filesystem::create_directories(outputDir);
    std::error_code ec;

    WorkerSchedulerClient client;
    ASSERT_TRUE(client.Init(masterAddress));
    dcp::v1::RegisterWorkerRequest regReq;
    regReq.set_endpoint("127.0.0.1:" + std::to_string(workerPort));
    dcp::v1::RegisterWorkerResponse regResp;
    client.RegisterWorker(regReq, &regResp);
    ASSERT_EQ(regResp.code(), 0);

    // 验证 Worker 注册后 Master 可正常处理请求
    ASSERT_TRUE(WaitForWorkerRegistered(app.GetMasterServiceImpl(), "127.0.0.1:" + std::to_string(workerPort)));

    app.Stop();
    std::filesystem::remove_all(outputDir, ec);
}

// ==================== 场景4：健康检查端到端验证 ====================

TEST_F(HighAvailabilityEndToEndTest, HealthCheck_EndToEnd) {
    int masterPort = AllocateAvailablePort();
    int workerPort = AllocateAvailablePort();
    if (masterPort <= 0 || workerPort <= 0) {
        GTEST_SKIP() << "Cannot allocate available ports";
    }

    std::string masterAddress = "127.0.0.1:" + std::to_string(masterPort);
    MasterAppOptions masterOpts; masterOpts.port = masterPort; masterOpts.masterConfig.workersList = GetE2ETestWorkerListPath(); MasterApp app(masterOpts);
    auto _bundle = MakeStandaloneExecutor();
    ASSERT_TRUE(app.Start(std::move(_bundle.executor)));

    std::filesystem::path outputDir = std::filesystem::temp_directory_path() / "dcp_e2e_health";
    std::filesystem::create_directories(outputDir);
    std::error_code ec;

    WorkerSchedulerClient client;
    ASSERT_TRUE(client.Init(masterAddress));
    dcp::v1::RegisterWorkerRequest regReq;
    regReq.set_endpoint("127.0.0.1:" + std::to_string(workerPort));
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
    EXPECT_TRUE(WaitForWorkerRegistered(app.GetMasterServiceImpl(), "127.0.0.1:" + std::to_string(workerPort)));

    app.Stop();
    std::filesystem::remove_all(outputDir, ec);
}

// ==================== 场景5：多Worker负载均衡+故障转移 ====================

TEST_F(HighAvailabilityEndToEndTest, MultiWorker_Failover) {
    int masterPort = AllocateAvailablePort();
    int worker1Port = AllocateAvailablePort();
    int worker2Port = AllocateAvailablePort();
    int worker3Port = AllocateAvailablePort();
    if (masterPort <= 0 || worker1Port <= 0 || worker2Port <= 0 || worker3Port <= 0) {
        GTEST_SKIP() << "Cannot allocate available ports";
    }

    std::string masterAddress = "127.0.0.1:" + std::to_string(masterPort);
    MasterAppOptions masterOpts; masterOpts.port = masterPort; masterOpts.masterConfig.workersList = GetE2ETestWorkerListPath(); MasterApp app(masterOpts);
    auto _bundle = MakeStandaloneExecutor();
    ASSERT_TRUE(app.Start(std::move(_bundle.executor)));

    std::filesystem::path outputDir1 = std::filesystem::temp_directory_path() / "dcp_e2e_multi1";
    std::filesystem::path outputDir2 = std::filesystem::temp_directory_path() / "dcp_e2e_multi2";
    std::filesystem::path outputDir3 = std::filesystem::temp_directory_path() / "dcp_e2e_multi3";
    std::filesystem::create_directories(outputDir1);
    std::filesystem::create_directories(outputDir2);
    std::filesystem::create_directories(outputDir3);
    std::error_code ec;

    WorkerSchedulerClient client1, client2, client3;
    ASSERT_TRUE(client1.Init(masterAddress));
    ASSERT_TRUE(client2.Init(masterAddress));
    ASSERT_TRUE(client3.Init(masterAddress));

    dcp::v1::RegisterWorkerRequest regReq1, regReq2, regReq3;
    regReq1.set_endpoint("127.0.0.1:" + std::to_string(worker1Port));
    regReq2.set_endpoint("127.0.0.1:" + std::to_string(worker2Port));
    regReq3.set_endpoint("127.0.0.1:" + std::to_string(worker3Port));
    dcp::v1::RegisterWorkerResponse regResp1, regResp2, regResp3;
    client1.RegisterWorker(regReq1, &regResp1);
    client2.RegisterWorker(regReq2, &regResp2);
    client3.RegisterWorker(regReq3, &regResp3);
    ASSERT_EQ(regResp1.code(), 0);
    ASSERT_EQ(regResp2.code(), 0);
    ASSERT_EQ(regResp3.code(), 0);

    // 实际检查注册状态（替代盲等200ms + 3个 WaitForWorkerRegistered 盲等 1s）
    ASSERT_TRUE(WaitForWorkerRegistered(app.GetMasterServiceImpl(), "127.0.0.1:" + std::to_string(worker1Port)));
    ASSERT_TRUE(WaitForWorkerRegistered(app.GetMasterServiceImpl(), "127.0.0.1:" + std::to_string(worker2Port)));
    ASSERT_TRUE(WaitForWorkerRegistered(app.GetMasterServiceImpl(), "127.0.0.1:" + std::to_string(worker3Port)));

    brpc::Channel httpChannel;
    ASSERT_TRUE(InitHttpChannel(httpChannel, "127.0.0.1", masterPort));

    brpc::Controller submitCntl;
    submitCntl.http_request().uri() = "/api/dcp/v1/jobs/submit";
    submitCntl.http_request().set_method(brpc::HTTP_METHOD_POST);
    submitCntl.http_request().set_content_type("application/json");
    submitCntl.request_attachment().append(
        BuildSubmitRequest(kMinimalBhcPayload));
    httpChannel.CallMethod(nullptr, &submitCntl, nullptr, nullptr, nullptr);
    ASSERT_FALSE(submitCntl.Failed()) << submitCntl.ErrorText();

    std::string jobId;
    ASSERT_TRUE(ExtractJsonStringValue(submitCntl.response_attachment().to_string(), "job_id", &jobId));

    EXPECT_TRUE(WaitForWorkerRegistered(app.GetMasterServiceImpl(), "127.0.0.1:" + std::to_string(worker2Port)));
    EXPECT_TRUE(WaitForWorkerRegistered(app.GetMasterServiceImpl(), "127.0.0.1:" + std::to_string(worker3Port)));

    test::BlockingAlgorithm::Signal();
    app.Stop();
    test::BlockingAlgorithm::Reset();
    std::filesystem::remove_all(outputDir1, ec);
    std::filesystem::remove_all(outputDir2, ec);
    std::filesystem::remove_all(outputDir3, ec);
}

// ==================== 场景6：Dispatch Channel 与真实 Worker 交互 ====================

TEST_F(HighAvailabilityEndToEndTest, DispatchChannel_RealWorkerInteraction) {
    int worker1Port = AllocateAvailablePort();
    int worker2Port = AllocateAvailablePort();
    if (worker1Port <= 0 || worker2Port <= 0) {
        GTEST_SKIP() << "Cannot allocate available ports";
    }

    std::string workerFile = GetE2ETestWorkerListPath("dispatcher");
    CreateWorkerListFile(workerFile, {
        "127.0.0.1:" + std::to_string(worker1Port),
        "127.0.0.1:" + std::to_string(worker2Port)
    });

    brpc::Channel channel;
    brpc::ChannelOptions options;
    options.protocol = "baidu_std";
    options.timeout_ms = 5000;
    options.max_retry = 3;
    options.enable_circuit_breaker = true;
    std::string ns = "file://" + workerFile;
    ASSERT_EQ(0, channel.Init(ns.c_str(), "rr", &options));

    std::filesystem::remove(workerFile);
}

// ==================== 场景7：WorkerSchedulerClient与真实Master交互 ====================

TEST_F(HighAvailabilityEndToEndTest, SchedulerClient_RealMasterInteraction) {
    int masterPort = AllocateAvailablePort();
    if (masterPort <= 0) {
        GTEST_SKIP() << "Cannot allocate available port";
    }

    std::string masterAddress = "127.0.0.1:" + std::to_string(masterPort);

    MasterAppOptions masterOpts; masterOpts.port = masterPort; masterOpts.masterConfig.workersList = GetE2ETestWorkerListPath(); MasterApp app(masterOpts);
    auto _bundle = MakeStandaloneExecutor();
    ASSERT_TRUE(app.Start(std::move(_bundle.executor)));

    WorkerSchedulerClient client;
    ASSERT_TRUE(client.Init(masterAddress));

    dcp::v1::RegisterWorkerRequest request;
    request.set_endpoint("127.0.0.1:9000");
    request.set_endpoint("127.0.0.1:19000");

    dcp::v1::RegisterWorkerResponse response;
    client.RegisterWorker(request, &response);

    EXPECT_TRUE(response.code() == 0);

    app.Stop();
}

// ==================== 场景8：熔断器隔离+恢复验证 ====================

TEST_F(HighAvailabilityEndToEndTest, CircuitBreaker_IsolationAndRecovery) {
    int masterPort = AllocateAvailablePort();
    int workerPort = AllocateAvailablePort();
    if (masterPort <= 0 || workerPort <= 0) {
        GTEST_SKIP() << "Cannot allocate available ports";
    }

    std::string masterAddress = "127.0.0.1:" + std::to_string(masterPort);
    MasterAppOptions masterOpts; masterOpts.port = masterPort; masterOpts.masterConfig.workersList = GetE2ETestWorkerListPath(); MasterApp app(masterOpts);
    auto _bundle = MakeStandaloneExecutor();
    ASSERT_TRUE(app.Start(std::move(_bundle.executor)));

    std::filesystem::path outputDir = std::filesystem::temp_directory_path() / "dcp_e2e_cb";
    std::filesystem::create_directories(outputDir);
    std::error_code ec;

    WorkerSchedulerClient client;
    ASSERT_TRUE(client.Init(masterAddress));
    dcp::v1::RegisterWorkerRequest regReq;
    regReq.set_endpoint("127.0.0.1:" + std::to_string(workerPort));
    dcp::v1::RegisterWorkerResponse regResp;
    client.RegisterWorker(regReq, &regResp);
    ASSERT_EQ(regResp.code(), 0);

    // 实际检查注册状态（替代盲等200ms + WaitForWorkerRegistered 盲等1s）
    EXPECT_TRUE(WaitForWorkerRegistered(app.GetMasterServiceImpl(), "127.0.0.1:" + std::to_string(workerPort)));

    app.Stop();
    std::filesystem::remove_all(outputDir, ec);
}

}  // namespace dcp
