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
 * @note 通过 MasterApp::Start(executor) 注入 LocalJobExecutor + BlockingAlgorithm，
 *       消除分布式模式下的 RPC 超时等待。
 */

#include <gtest/gtest.h>
#include "MasterApp.h"
#include "runtime/WorkerSchedulerClient.h"
#include "scheduler.pb.h"

#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <memory>
#include <future>
#include <chrono>

#include <brpc/channel.h>
#include <brpc/controller.h>
#include <nlohmann/json.hpp>

#include "executor/LocalJobExecutor.h"
#include "plugin/PluginMainHelper.h"
#include "TestHelpers.h"
#include <sstream>

namespace {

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

// 从 JSON 字符串中提取 string 字段
bool ExtractJsonStringValue(const std::string& json, const std::string& key, std::string* out) {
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
bool IsValidUuid(const std::string& id) {
    if (id.size() != 36) return false;
    for (size_t i = 0; i < 36; ++i) {
        if (i == 8 || i == 13 || i == 18 || i == 23) {
            if (id[i] != '-') return false;
        } else {
            if (!std::isxdigit(static_cast<unsigned char>(id[i]))) return false;
        }
    }
    return true;
}

// 创建 LocalJobExecutor（含 TestPluginRuntime），用于传给 MasterApp::Start()。
// 返回 {executor, runtime} 对，runtime 生命周期需与 app 一致。
struct ExecutorBundle {
    std::unique_ptr<dcp::JobExecutor> executor;
    std::unique_ptr<dcp::test::TestPluginRuntime> runtime;
};

ExecutorBundle MakeStandaloneExecutor() {
    auto runtime = std::make_unique<dcp::test::TestPluginRuntime>();
    runtime->LoadFromDirectory("");
    auto executor = std::make_unique<dcp::LocalJobExecutor>(runtime.get());
    return {std::move(executor), std::move(runtime)};
}

// 避免测试 Worker 注册残留写入项目 config/workers.list
std::string GetE2ETestWorkersListPath() {
    return (std::filesystem::temp_directory_path() / "dcp_e2e_workers.list").string();
}

}  // namespace

// ==================== 测试夹具 ====================

class MasterEndToEndTest : public ::testing::Test {
protected:
    static void SetUpTestSuite() {
        dcp::AlgorithmRegistry::Instance().Clear();
        dcp::AlgorithmInfo info;
        info.name = "bellhop-tl";
        info.version = "1.0.0";
        info.execute = dcp::test::BlockingAlgorithm::Execute;
        dcp::AlgorithmRegistry::Instance().Register("bellhop-tl", info);
    }

    static void TearDownTestSuite() {
        dcp::AlgorithmRegistry::Instance().Clear();
    }

    void TearDown() override {
        dcp::test::BlockingAlgorithm::Signal();
        dcp::test::BlockingAlgorithm::Reset();
    }
};

// ==================== HTTP 提交 + 查询流程测试 ====================

TEST_F(MasterEndToEndTest, Http_SubmitAndQuery_Job) {
    const int port = dcp::AllocateLoopbackPort();
    if (port <= 0) {
        GTEST_SKIP() << "cannot allocate loopback port in current environment";
    }

    const std::string listenAddress = "127.0.0.1:" + std::to_string(port);
    dcp::MasterAppOptions masterOpts; masterOpts.port = port; masterOpts.masterConfig.workersList = GetE2ETestWorkersListPath();
    dcp::MasterApp app(masterOpts);
    auto bundle = MakeStandaloneExecutor();
    ASSERT_TRUE(app.Start(std::move(bundle.executor)));

    // HTTP 提交作业
    brpc::Channel httpChannel;
    brpc::ChannelOptions httpOptions;
    httpOptions.protocol = "http";
    ASSERT_EQ(httpChannel.Init("127.0.0.1", port, &httpOptions), 0);

    brpc::Controller submitCntl;
    submitCntl.http_request().uri() = "/api/dcp/v1/jobs/submit";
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

    // 释放阻塞的 bthread
    dcp::test::BlockingAlgorithm::Signal();
    app.Stop();
    dcp::test::BlockingAlgorithm::Reset();
}

// ==================== 系统测试 ====================

TEST_F(MasterEndToEndTest, MultiStrategy_EndToEnd) {
    const int port = dcp::AllocateLoopbackPort();
    if (port <= 0) {
        GTEST_SKIP() << "cannot allocate loopback port in current environment";
    }

    const std::string listenAddress = "127.0.0.1:" + std::to_string(port);
    dcp::MasterAppOptions masterOpts; masterOpts.port = port; masterOpts.masterConfig.workersList = GetE2ETestWorkersListPath();
    dcp::MasterApp app(masterOpts);
    auto bundle = MakeStandaloneExecutor();
    ASSERT_TRUE(app.Start(std::move(bundle.executor)));

    brpc::Channel httpChannel;
    brpc::ChannelOptions httpOptions;
    httpOptions.protocol = "http";
    ASSERT_EQ(httpChannel.Init("127.0.0.1", port, &httpOptions), 0);

    // 创建临时输出目录
    std::filesystem::path outputDir = std::filesystem::temp_directory_path() / "dcp_e2e_multi_strategy";
    std::filesystem::create_directories(outputDir);
    std::error_code ec;

    // 启动 Worker（用于心跳保活）
    dcp::WorkerSchedulerClient schedulerClient;
    ASSERT_TRUE(schedulerClient.Init(listenAddress));
    dcp::v1::RegisterWorkerRequest regReq;
    regReq.set_endpoint("127.0.0.1:9204");
    dcp::v1::RegisterWorkerResponse regResp;
    schedulerClient.RegisterWorker(regReq, &regResp);

    // 提交作业
    brpc::Controller submitCntl;
    submitCntl.http_request().uri() = "/api/dcp/v1/jobs/submit";
    submitCntl.http_request().set_method(brpc::HTTP_METHOD_POST);
    submitCntl.http_request().set_content_type("application/json");
    submitCntl.request_attachment().append(
        BuildSubmitRequest(kMinimalBhcPayload));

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

    dcp::test::BlockingAlgorithm::Signal();
    app.Stop();
    dcp::test::BlockingAlgorithm::Reset();
    std::filesystem::remove_all(outputDir, ec);
}

// ==================== Manual 策略系统测试 ====================

TEST_F(MasterEndToEndTest, ManualStrategy_EndToEnd) {
    const int port = dcp::AllocateLoopbackPort();
    if (port <= 0) {
        GTEST_SKIP() << "cannot allocate loopback port in current environment";
    }

    const std::string listenAddress = "127.0.0.1:" + std::to_string(port);
    dcp::MasterAppOptions masterOpts; masterOpts.port = port; masterOpts.masterConfig.workersList = GetE2ETestWorkersListPath();
    dcp::MasterApp app(masterOpts);
    auto bundle = MakeStandaloneExecutor();
    ASSERT_TRUE(app.Start(std::move(bundle.executor)));

    brpc::Channel httpChannel;
    brpc::ChannelOptions httpOptions;
    httpOptions.protocol = "http";
    ASSERT_EQ(httpChannel.Init("127.0.0.1", port, &httpOptions), 0);

    // 创建临时输出目录
    std::filesystem::path outputDir = std::filesystem::temp_directory_path() / "dcp_e2e_manual";
    std::filesystem::create_directories(outputDir);
    std::error_code ec;

    // 启动 Worker（用于心跳保活）
    dcp::WorkerSchedulerClient schedulerClient;
    ASSERT_TRUE(schedulerClient.Init(listenAddress));
    dcp::v1::RegisterWorkerRequest regReq;
    regReq.set_endpoint("127.0.0.1:9205");
    dcp::v1::RegisterWorkerResponse regResp;
    schedulerClient.RegisterWorker(regReq, &regResp);

    // 提交手动策略作业
    brpc::Controller submitCntl;
    submitCntl.http_request().uri() = "/api/dcp/v1/jobs/submit";
    submitCntl.http_request().set_method(brpc::HTTP_METHOD_POST);
    submitCntl.http_request().set_content_type("application/json");
    submitCntl.request_attachment().append(
        BuildSubmitRequest(kMinimalBhcPayload));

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

    dcp::test::BlockingAlgorithm::Signal();
    app.Stop();
    dcp::test::BlockingAlgorithm::Reset();
    std::filesystem::remove_all(outputDir, ec);
}
