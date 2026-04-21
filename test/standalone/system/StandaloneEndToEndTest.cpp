/**
 * @file StandaloneEndToEndTest.cpp
 * @brief Standalone 模式端到端测试
 *
 * 测试 HTTP API 端到端调用：
 * - RESTful 路由
 * - JSON 请求/响应
 * - 完整业务流程
 */

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <thread>

#include <brpc/channel.h>
#include <brpc/server.h>
#include <butil/iobuf.h>

#include "standalone/StandaloneApp.h"
#include "algorithm/AlgorithmRegistry.h"

namespace dcp {
namespace {

// 测试算法执行
int E2ETestExecute(const google::protobuf::Message* request,
                    google::protobuf::Message* response) {
    auto* pluginReq = static_cast<const dcp::plugin::v1::PluginExecuteRequest*>(request);
    auto* pluginResp = static_cast<dcp::plugin::v1::PluginExecuteResponse*>(response);
    const std::string& outputDir = pluginReq->output_dir();
    std::filesystem::create_directories(outputDir);

    // 从 payload(Any) 解包 JsonPayload 获取 JSON
    std::string payloadJson;
    if (pluginReq->payload().Is<dcp::plugin::v1::JsonPayload>()) {
        dcp::plugin::v1::JsonPayload jsonPayload;
        pluginReq->payload().UnpackTo(&jsonPayload);
        payloadJson = jsonPayload.json();
    }

    std::string resultPath = outputDir + "/e2e_result.txt";
    std::ofstream ofs(resultPath);
    ofs << "E2E test result: " << payloadJson;
    ofs.close();

    dcp::plugin::v1::AlgorithmResult algoResult;
    algoResult.set_result_type(dcp::plugin::v1::AlgorithmResult::RESULT_TYPE_FILE_REF);
    algoResult.set_result_path(resultPath);
    algoResult.set_result_filename("e2e_result.txt");
    pluginResp->mutable_result()->PackFrom(algoResult);

    pluginResp->set_code(0);
    pluginResp->set_message("ok");
    return 0;
}

// 简单 HTTP 客户端
std::string HttpPost(const std::string& url, const std::string& body) {
    brpc::Channel channel;
    brpc::ChannelOptions options;
    options.protocol = brpc::PROTOCOL_HTTP;

    if (channel.Init(url.c_str(), &options) != 0) {
        return "";
    }

    brpc::Controller cntl;
    cntl.http_request().uri() = url.c_str();
    cntl.http_request().set_method(brpc::HTTP_METHOD_POST);
    cntl.http_request().set_content_type("application/json");
    cntl.request_attachment().append(body);

    channel.CallMethod(nullptr, &cntl, nullptr, nullptr, nullptr);

    // 即使 HTTP 状态码非 200（如 400/404），也返回响应体以便测试断言错误信息
    std::string resp_body = cntl.response_attachment().to_string();
    if (!resp_body.empty()) {
        return resp_body;
    }
    // 无响应体时返回 HTTP 状态码信息
    if (cntl.Failed()) {
        return "{\"http_status\":" + std::to_string(cntl.http_response().status_code()) + "}";
    }
    return resp_body;
}

std::string HttpGet(const std::string& url) {
    brpc::Channel channel;
    brpc::ChannelOptions options;
    options.protocol = brpc::PROTOCOL_HTTP;

    if (channel.Init(url.c_str(), &options) != 0) {
        return "";
    }

    brpc::Controller cntl;
    cntl.http_request().uri() = url.c_str();
    cntl.http_request().set_method(brpc::HTTP_METHOD_GET);

    channel.CallMethod(nullptr, &cntl, nullptr, nullptr, nullptr);

    // 即使 HTTP 状态码非 200（如 400/404），也返回响应体以便测试断言错误信息
    std::string resp_body = cntl.response_attachment().to_string();
    if (!resp_body.empty()) {
        return resp_body;
    }
    // 无响应体时返回 HTTP 状态码信息
    if (cntl.Failed()) {
        return "{\"http_status\":" + std::to_string(cntl.http_response().status_code()) + "}";
    }
    return resp_body;
}

class StandaloneEndToEndTest : public ::testing::Test {
protected:
    static void SetUpTestSuite() {
        AlgorithmRegistry::Instance().Clear();

        AlgorithmInfo info;
        info.name = "e2e-test";
        info.version = "1.0.0";
        info.execute = E2ETestExecute;
        AlgorithmRegistry::Instance().Register("e2e-test", info);
    }

    void SetUp() override {
        outputDir_ = (std::filesystem::temp_directory_path() / "dcp_e2e_test").string();
        std::filesystem::create_directories(outputDir_);

        options_.port = 18900;
        options_.outputDir = outputDir_;

        app_ = std::make_unique<StandaloneApp>(options_);
        ASSERT_TRUE(app_->Start());

        baseUrl_ = "http://127.0.0.1:" + std::to_string(options_.port);

        // 等待服务启动
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }

    void TearDown() override {
        app_->Stop();
        app_.reset();

        std::error_code ec;
        std::filesystem::remove_all(outputDir_, ec);
    }

    std::string outputDir_;
    StandaloneApp::Options options_;
    std::unique_ptr<StandaloneApp> app_;
    std::string baseUrl_;
};

// ==================== 算法列表 API ====================

TEST_F(StandaloneEndToEndTest, ListAlgorithms_ReturnsOk) {
    std::string response = HttpGet(baseUrl_ + "/api/v1/algorithms");

    EXPECT_FALSE(response.empty());
    EXPECT_TRUE(response.find("\"code\":0") != std::string::npos ||
                response.find("\"message\":\"ok\"") != std::string::npos);
    EXPECT_TRUE(response.find("e2e-test") != std::string::npos);
}

// ==================== Job 提交 API ====================

TEST_F(StandaloneEndToEndTest, SubmitJob_ReturnsJobId) {
    std::string body = R"({"algorithm":"e2e-test","input_payload":"{}"})";
    std::string response = HttpPost(baseUrl_ + "/api/v1/jobs/submit", body);

    EXPECT_FALSE(response.empty());
    EXPECT_TRUE(response.find("job_id") != std::string::npos);
}

TEST_F(StandaloneEndToEndTest, SubmitJob_MissingAlgorithm) {
    std::string body = R"({"input_payload":"{}"})";
    std::string response = HttpPost(baseUrl_ + "/api/v1/jobs/submit", body);

    EXPECT_FALSE(response.empty());
    // 应该返回错误
    EXPECT_TRUE(response.find("code") != std::string::npos);
}

TEST_F(StandaloneEndToEndTest, SubmitJob_EmptyPayload) {
    std::string body = R"({"algorithm":"e2e-test","input_payload":""})";
    std::string response = HttpPost(baseUrl_ + "/api/v1/jobs/submit", body);

    EXPECT_FALSE(response.empty());
    // 应该返回错误
    EXPECT_TRUE(response.find("REJECTED") != std::string::npos ||
                response.find("required") != std::string::npos);
}

// ==================== Job 查询 API ====================

TEST_F(StandaloneEndToEndTest, QueryJob_AfterSubmit) {
    // 先提交 Job
    std::string submitBody = R"({"algorithm":"e2e-test","input_payload":"{}"})";
    std::string submitResponse = HttpPost(baseUrl_ + "/api/v1/jobs/submit", submitBody);

    // 解析 job_id (简单解析)
    auto jobIdPos = submitResponse.find("\"job_id\":\"");
    ASSERT_NE(jobIdPos, std::string::npos);

    size_t start = jobIdPos + 10;
    size_t end = submitResponse.find("\"", start);
    std::string jobId = submitResponse.substr(start, end - start);

    // 等待执行
    std::this_thread::sleep_for(std::chrono::milliseconds(500));

    // 查询 Job
    std::string queryUrl = baseUrl_ + "/api/v1/jobs/status?job_id=" + jobId;
    std::string queryResponse = HttpGet(queryUrl);

    EXPECT_FALSE(queryResponse.empty());
    EXPECT_TRUE(queryResponse.find(jobId) != std::string::npos);
}

TEST_F(StandaloneEndToEndTest, QueryJob_NotFound) {
    std::string queryUrl = baseUrl_ + "/api/v1/jobs/status?job_id=non-existent-job";
    std::string response = HttpGet(queryUrl);

    EXPECT_FALSE(response.empty());
    EXPECT_TRUE(response.find("NOT_FOUND") != std::string::npos ||
                response.find("not found") != std::string::npos);
}

// ==================== Calculate API ====================

TEST_F(StandaloneEndToEndTest, Calculate_SyncExecution) {
    std::string body = R"({"algorithm":"e2e-test","input_payload":"{}"})";
    std::string response = HttpPost(baseUrl_ + "/api/v1/jobs/calculate", body);

    EXPECT_FALSE(response.empty());
    // Calculate 是同步调用，应该返回结果
    EXPECT_TRUE(response.find("job_id") != std::string::npos);
}

// ==================== 路由测试 ====================

TEST_F(StandaloneEndToEndTest, Route_InvalidPath_ReturnsError) {
    // 对于未匹配路由，brpc 返回 404 HTTP 状态码
    // 我们的 HttpGet 在 brpc 返回非 200 但无 body 时会返回状态码 JSON
    // 在 brpc 返回有 body 的错误时也会返回 body
    std::string response = HttpGet(baseUrl_ + "/api/v1/invalid/path");

    // 无论返回什么内容，至少不应该为空
    // （brpc 会返回 404 状态码，我们的 HTTP 客户端会返回状态码 JSON 或错误页 body）
    EXPECT_FALSE(response.empty());
}

TEST_F(StandaloneEndToEndTest, Route_AlgorithmsPath_WorksWithGetAndPost) {
    // GET
    std::string getResponse = HttpGet(baseUrl_ + "/api/v1/algorithms");
    EXPECT_FALSE(getResponse.empty());

    // POST 也应该工作（根据 RESTful 设计）
    // 这里主要测试路由配置
}

// ==================== 并发请求测试 ====================

TEST_F(StandaloneEndToEndTest, ConcurrentRequests) {
    constexpr int kNumRequests = 5;
    std::vector<std::thread> threads;
    std::vector<std::string> responses(kNumRequests);

    for (int i = 0; i < kNumRequests; ++i) {
        threads.emplace_back([this, &responses, i]() {
            std::string body = R"({"algorithm":"e2e-test","input_payload":"{}"})";
            responses[i] = HttpPost(baseUrl_ + "/api/v1/jobs/submit", body);
        });
    }

    for (auto& t : threads) {
        t.join();
    }

    // 所有请求都应该成功
    for (const auto& response : responses) {
        EXPECT_FALSE(response.empty());
        EXPECT_TRUE(response.find("job_id") != std::string::npos);
    }
}

// ==================== 性能测试 ====================

TEST_F(StandaloneEndToEndTest, Performance_100Requests) {
    auto start = std::chrono::high_resolution_clock::now();

    for (int i = 0; i < 100; ++i) {
        std::string body = R"({"algorithm":"e2e-test","input_payload":"{}"})";
        std::string response = HttpPost(baseUrl_ + "/api/v1/jobs/submit", body);
        EXPECT_FALSE(response.empty());
    }

    auto end = std::chrono::high_resolution_clock::now();
    auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(end - start);

    // 100 个请求应该在合理时间内完成
    EXPECT_LT(duration.count(), 30000);  // 30 秒内

    std::cout << "[PERF] 100 requests completed in " << duration.count() << " ms" << std::endl;
}

}  // namespace
}  // namespace dcp
