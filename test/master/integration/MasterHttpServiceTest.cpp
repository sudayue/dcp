/**
 * @file MasterHttpServiceTest.cpp
 * @brief Master HTTP 服务集成测试
 *
 * 北向 HTTP 已切换为 cpp-httplib + nlohmann/json（R10）；本文件保留全部
 * characterization/golden 断言：HTTP 层用例通过 brpc HTTP Channel 发真实请求，
 * 进程内用例直接调用 HttpGateway::Handle 的传输无关接口。
 */

#include <algorithm>
#include <chrono>
#include <cstring>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <brpc/channel.h>
#include <brpc/controller.h>
#include <brpc/http_status_code.h>
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include <unistd.h>

#include "Http/HttpGateway.h"
#include "Job/JobService.h"
#include "Job/JobRegistry.h"
#include "App/MasterApp.h"
#include "PortUtils.h"
#include "RouteWorkerTestServer.h"
#include "Runtime/RuntimeDb.h"
#include "Worker/WorkerService.h"
#include "../../support/AsyncExecution.h"

namespace {

// 完整 bhc JSON
const char* kMinimalBhcPayload =
    R"({"freq":[100,200],"NumThreads":2,"is_Velocity":false,"Box":{"r":5.0,"z":500.0},"deltas":0.0,"BeamType":"B","BeamWidth":"Fill","CurvatureType":"Zero","BeamShift":"None","GridType":"Rectangular","SourceType":"Point","RunType":"Coherent","Angles":{"Start":-15.0,"End":15.0,"NumRays":21},"RecvRange":{"Start":0.0,"End":1000.0,"NRr":11},"RecvDepth":{"Start":0.0,"End":200.0,"NRz":11},"SrcDepth":[50.0],"SSP":{"Dim1":{"Depth":[0.0,250.0,500.0],"C":[1500.0,1500.0,1500.0],"AlphaI":[0.0,0.0,0.0],"BetaR":[0.0,0.0,0.0],"BetaI":[0.0,0.0,0.0],"Density":[1.0,1.0,1.0]}},"Boundary":{"Surface":{"type":"vacuum","InputType":"None","Shape":{"Distance":[],"Depth":[]}},"Bottom":{"type":"halfspace","InputType":"None","halfspace":{"Depth":500.0,"AlphaR":1600.0,"AlphaI":0.2,"BetaR":0.0,"BetaI":0.0,"Density":1.8},"Shape":{"Distance":[],"Depth":[]}}},"ReflCoef":{"Surface":{"R":[],"theta":[],"phi":[]},"Bottom":{"R":[],"theta":[],"phi":[]}},"SBP":{"theta":[0.0],"pat":[1.0]}})";

// 测试用 route_key（含斜杠，覆盖多段路径解析），与 RouteWorkerTestServer 注册的 route_key 一致
constexpr const char* kRouteKey = "model/1";
const std::string kSubmitUri = std::string("/api/dcp/v1/plugins/") + kRouteKey + "/jobs";
const std::string kCalculateUri = std::string("/api/dcp/v1/plugins/") + kRouteKey + "/calculate";
const std::string kLegacyCalculateUri = "/api/dcp/v1/jobs/calculate";

bool ExtractJsonStringValue(const std::string& json, const std::string& key, std::string* out)
{
    const std::string token = "\"" + key + "\":\"";
    const std::size_t begin = json.find(token);
    if (begin == std::string::npos)
        return false;
    const std::size_t valueBegin = begin + token.size();
    const std::size_t valueEnd = json.find('\"', valueBegin);
    if (valueEnd == std::string::npos || valueEnd <= valueBegin)
        return false;
    *out = json.substr(valueBegin, valueEnd - valueBegin);
    return true;
}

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

}  // namespace

TEST(MasterAppLifecycleTest, ConcurrentStartAndStopAreSerialized)
{
    const int port = dcp::test::AllocateAvailablePort();
    const int controlPort = dcp::test::AllocateAvailablePort();
    if (port <= 0 || controlPort <= 0) {
        GTEST_SKIP() << "cannot allocate loopback port";
    }

    dcp::MasterAppOptions options;
    options.port = port;
    options.workerControlPort = controlPort;
    dcp::MasterApp app(options);

    std::vector<int> started(4, 0);
    std::vector<std::thread> starters;
    for (std::size_t index = 0; index < started.size(); ++index) {
        starters.emplace_back([&app, &started, index]() { started[index] = app.Start(); });
    }
    for (auto& thread : starters) {
        thread.join();
    }
    for (int result : started) {
        EXPECT_TRUE(result);
    }

    std::vector<std::thread> stoppers;
    for (int index = 0; index < 4; ++index) {
        stoppers.emplace_back([&app]() { app.Stop(); });
    }
    for (auto& thread : stoppers) {
        thread.join();
    }

    EXPECT_TRUE(app.Start());
    app.Stop();
}

// ==================== Submit tests ====================

TEST(MasterHttpServiceTest, SubmitJob_Post)
{
    const int port = dcp::test::AllocateAvailablePort();
    const int workerControlPort = dcp::test::AllocateAvailablePort();
    const int workerPort = dcp::test::AllocateAvailablePort();
    if (port <= 0 || workerControlPort <= 0 || workerPort <= 0)
        GTEST_SKIP() << "cannot allocate loopback port";

    dcp::MasterAppOptions masterOpts;
    masterOpts.port = port;
    masterOpts.workerControlPort = workerControlPort;
    dcp::MasterApp app(masterOpts);
    ASSERT_TRUE(app.Start());
    dcp::test::RouteWorkerTestServer worker(workerPort, workerControlPort);
    ASSERT_TRUE(worker.Start());

    brpc::Channel ch;
    brpc::ChannelOptions opts;
    opts.protocol = "http";
    ASSERT_EQ(ch.Init("127.0.0.1", port, &opts), 0);

    brpc::Controller cntl;
    cntl.http_request().uri() = kSubmitUri;
    cntl.http_request().set_method(brpc::HTTP_METHOD_POST);
    cntl.http_request().set_content_type("application/json");
    cntl.request_attachment().append(kMinimalBhcPayload);

    ch.CallMethod(nullptr, &cntl, nullptr, nullptr, nullptr);
    ASSERT_FALSE(cntl.Failed()) << cntl.ErrorText();

    const std::string body = cntl.response_attachment().to_string();
    std::string jobId;
    ASSERT_TRUE(ExtractJsonStringValue(body, "job_id", &jobId));
    ASSERT_FALSE(jobId.empty());
    ASSERT_TRUE(IsValidUuid(jobId));

    app.Stop();
}

TEST(MasterHttpServiceTest, SubmitJob_InvalidJson)
{
    const int port = dcp::test::AllocateAvailablePort();
    if (port <= 0)
        GTEST_SKIP();

    dcp::MasterAppOptions masterOpts;
    masterOpts.port = port;
    dcp::MasterApp app(masterOpts);
    ASSERT_TRUE(app.Start());

    brpc::Channel ch;
    brpc::ChannelOptions opts;
    opts.protocol = "http";
    ASSERT_EQ(ch.Init("127.0.0.1", port, &opts), 0);

    brpc::Controller cntl;
    cntl.http_request().uri() = kSubmitUri;
    cntl.http_request().set_method(brpc::HTTP_METHOD_POST);
    cntl.http_request().set_content_type("application/json");
    cntl.request_attachment().append("not a valid json");

    ch.CallMethod(nullptr, &cntl, nullptr, nullptr, nullptr);
    ASSERT_TRUE(cntl.Failed()) << "expected invalid JSON to be rejected";
    ASSERT_GE(cntl.http_response().status_code(), 400);
    app.Stop();
}

TEST(MasterHttpServiceTest, SubmitJob_EmptyPayload)
{
    const int port = dcp::test::AllocateAvailablePort();
    if (port <= 0)
        GTEST_SKIP();

    dcp::MasterAppOptions masterOpts;
    masterOpts.port = port;
    dcp::MasterApp app(masterOpts);
    ASSERT_TRUE(app.Start());

    brpc::Channel ch;
    brpc::ChannelOptions opts;
    opts.protocol = "http";
    ASSERT_EQ(ch.Init("127.0.0.1", port, &opts), 0);

    brpc::Controller cntl;
    cntl.http_request().uri() = kSubmitUri;
    cntl.http_request().set_method(brpc::HTTP_METHOD_POST);
    cntl.http_request().set_content_type("application/json");
    cntl.request_attachment().append("");

    ch.CallMethod(nullptr, &cntl, nullptr, nullptr, nullptr);
    ASSERT_TRUE(cntl.Failed()) << "expected empty payload to be rejected";
    ASSERT_GE(cntl.http_response().status_code(), 400);
    app.Stop();
}

TEST(MasterHttpServiceTest, SubmitJob_QueueFullReturns503WithoutJobId)
{
    const int port = dcp::test::AllocateAvailablePort();
    const int workerControlPort = dcp::test::AllocateAvailablePort();
    const int workerPort = dcp::test::AllocateAvailablePort();
    if (port <= 0 || workerControlPort <= 0 || workerPort <= 0) {
        GTEST_SKIP() << "cannot allocate loopback port";
    }

    dcp::MasterAppOptions masterOptions;
    masterOptions.port = port;
    masterOptions.workerControlPort = workerControlPort;
    masterOptions.masterConfig.jobService.executor = {1, 1};
    dcp::MasterApp app(masterOptions);
    ASSERT_TRUE(app.Start());
    dcp::test::RouteWorkerTestServer worker(workerPort, workerControlPort);
    worker.BlockCalculate();
    ASSERT_TRUE(worker.Start());

    brpc::Channel channel;
    brpc::ChannelOptions channelOptions;
    channelOptions.protocol = "http";
    ASSERT_EQ(channel.Init("127.0.0.1", port, &channelOptions), 0);

    const auto submit = [&channel]() {
        brpc::Controller controller;
        controller.http_request().uri() = kSubmitUri;
        controller.http_request().set_method(brpc::HTTP_METHOD_POST);
        controller.http_request().set_content_type("application/json");
        controller.request_attachment().append(kMinimalBhcPayload);
        channel.CallMethod(nullptr, &controller, nullptr, nullptr, nullptr);
        return std::make_pair(controller.http_response().status_code(),
                              nlohmann::json::parse(controller.response_attachment().to_string()));
    };

    const auto runningResponse = submit();
    const bool calculateEntered = worker.WaitForCalculate(std::chrono::seconds(1));
    if (!calculateEntered) {
        worker.ReleaseCalculate();
        app.Stop();
        ADD_FAILURE() << "异步 Job 未进入 Worker Calculate";
        return;
    }
    const auto queuedResponse = submit();
    const auto rejectedResponse = submit();
    worker.ReleaseCalculate();

    EXPECT_EQ(brpc::HTTP_STATUS_OK, runningResponse.first);
    EXPECT_EQ(brpc::HTTP_STATUS_OK, queuedResponse.first);
    EXPECT_EQ(brpc::HTTP_STATUS_SERVICE_UNAVAILABLE, rejectedResponse.first);
    EXPECT_EQ(2002, rejectedResponse.second.at("code"));
    EXPECT_FALSE(rejectedResponse.second.contains("job_id"));

    app.Stop();
}

// ==================== Calculate tests ====================

TEST(MasterHttpServiceTest, Calculate_Post)
{
    const int port = dcp::test::AllocateAvailablePort();
    const int workerControlPort = dcp::test::AllocateAvailablePort();
    const int workerPort = dcp::test::AllocateAvailablePort();
    if (port <= 0 || workerControlPort <= 0 || workerPort <= 0)
        GTEST_SKIP() << "cannot allocate loopback port";

    dcp::MasterAppOptions masterOpts;
    masterOpts.port = port;
    masterOpts.workerControlPort = workerControlPort;
    dcp::MasterApp app(masterOpts);
    ASSERT_TRUE(app.Start());
    dcp::test::RouteWorkerTestServer worker(workerPort, workerControlPort);
    ASSERT_TRUE(worker.Start());

    brpc::Channel ch;
    brpc::ChannelOptions opts;
    opts.protocol = "http";
    ASSERT_EQ(ch.Init("127.0.0.1", port, &opts), 0);

    brpc::Controller cntl;
    cntl.http_request().uri() = kCalculateUri;
    cntl.http_request().set_method(brpc::HTTP_METHOD_POST);
    cntl.http_request().set_content_type("application/json");
    cntl.request_attachment().append(kMinimalBhcPayload);

    ch.CallMethod(nullptr, &cntl, nullptr, nullptr, nullptr);
    ASSERT_FALSE(cntl.Failed()) << cntl.ErrorText();

    const std::string body = cntl.response_attachment().to_string();
    const auto responseJson = nlohmann::json::parse(body);
    // 新契约：成功 body 直接是结果对象本身（无 result 外层）
    ASSERT_TRUE(responseJson.contains("accepted")) << body;
    EXPECT_EQ(responseJson.at("accepted"), true);
    EXPECT_EQ(worker.LastRouteKey(), kRouteKey);

    app.Stop();
}

TEST(MasterHttpServiceTest, CalculateContentTypeAndResponseContract)
{
    const int port = dcp::test::AllocateAvailablePort();
    const int workerControlPort = dcp::test::AllocateAvailablePort();
    const int workerPort = dcp::test::AllocateAvailablePort();
    if (port <= 0 || workerControlPort <= 0 || workerPort <= 0)
        GTEST_SKIP() << "cannot allocate loopback port";

    dcp::MasterAppOptions masterOptions;
    masterOptions.port = port;
    masterOptions.workerControlPort = workerControlPort;
    dcp::MasterApp app(masterOptions);
    ASSERT_TRUE(app.Start());
    dcp::test::RouteWorkerTestServer worker(workerPort, workerControlPort);
    ASSERT_TRUE(worker.Start());

    brpc::Channel channel;
    brpc::ChannelOptions channelOptions;
    channelOptions.protocol = "http";
    ASSERT_EQ(channel.Init("127.0.0.1", port, &channelOptions), 0);

    const std::vector<std::string> contentTypes = {"", "application/json", "text/plain"};
    for (const auto& contentType : contentTypes) {
        brpc::Controller controller;
        controller.http_request().uri() = kCalculateUri;
        controller.http_request().set_method(brpc::HTTP_METHOD_POST);
        if (!contentType.empty()) {
            controller.http_request().set_content_type(contentType);
        }
        controller.request_attachment().append(kMinimalBhcPayload);

        channel.CallMethod(nullptr, &controller, nullptr, nullptr, nullptr);

        ASSERT_FALSE(controller.Failed()) << contentType << ": " << controller.ErrorText();
        EXPECT_EQ(brpc::HTTP_STATUS_OK, controller.http_response().status_code());
        const auto responseJson = nlohmann::json::parse(controller.response_attachment().to_string());
        // 新契约：成功 body = 结果对象本身，无 message/status/result 信封
        EXPECT_EQ(1U, responseJson.size());
        EXPECT_EQ(true, responseJson.at("accepted"));
        EXPECT_FALSE(responseJson.contains("code"));
        EXPECT_FALSE(responseJson.contains("status"));
        EXPECT_FALSE(responseJson.contains("result"));
        EXPECT_FALSE(responseJson.contains("job_id"));
    }

    app.Stop();
}

TEST(MasterHttpServiceTest, Calculate_LegacyIdRequest)
{
    const int port = dcp::test::AllocateAvailablePort();
    const int workerControlPort = dcp::test::AllocateAvailablePort();
    const int workerPort = dcp::test::AllocateAvailablePort();
    if (port <= 0 || workerControlPort <= 0 || workerPort <= 0)
        GTEST_SKIP() << "cannot allocate loopback port";

    dcp::MasterAppOptions masterOptions;
    masterOptions.port = port;
    masterOptions.workerControlPort = workerControlPort;
    dcp::MasterApp app(masterOptions);
    ASSERT_TRUE(app.Start());
    dcp::test::RouteWorkerTestServer worker(workerPort, workerControlPort);
    ASSERT_TRUE(worker.Start(7));

    brpc::Channel channel;
    brpc::ChannelOptions channelOptions;
    channelOptions.protocol = "http";
    ASSERT_EQ(channel.Init("127.0.0.1", port, &channelOptions), 0);

    brpc::Controller controller;
    controller.http_request().uri() = kLegacyCalculateUri;
    controller.http_request().set_method(brpc::HTTP_METHOD_POST);
    controller.http_request().set_content_type("application/json");
    controller.request_attachment().append(R"({"id":7,"input_payload":{"freq":[100,200]}})");

    channel.CallMethod(nullptr, &controller, nullptr, nullptr, nullptr);
    ASSERT_FALSE(controller.Failed()) << controller.ErrorText();
    const auto forwardedPayload = nlohmann::json::parse(worker.LastPayloadJson());
    EXPECT_EQ(forwardedPayload.size(), 1);
    EXPECT_EQ(forwardedPayload.at("freq"), nlohmann::json::array({100, 200}));

    const auto responseJson = nlohmann::json::parse(controller.response_attachment().to_string());
    // 新契约：成功 body 直接是结果对象本身（无 result 外层）
    EXPECT_EQ(responseJson.at("accepted"), true);

    app.Stop();
}

TEST(MasterHttpServiceTest, Calculate_LegacyIdValidation)
{
    const int port = dcp::test::AllocateAvailablePort();
    const int workerControlPort = dcp::test::AllocateAvailablePort();
    if (port <= 0 || workerControlPort <= 0)
        GTEST_SKIP() << "cannot allocate loopback port";

    dcp::MasterAppOptions masterOptions;
    masterOptions.port = port;
    masterOptions.workerControlPort = workerControlPort;
    dcp::MasterApp app(masterOptions);
    ASSERT_TRUE(app.Start());

    brpc::Channel channel;
    brpc::ChannelOptions channelOptions;
    channelOptions.protocol = "http";
    ASSERT_EQ(channel.Init("127.0.0.1", port, &channelOptions), 0);

    const auto sendLegacyCalculate = [&channel](const std::string& requestBody) {
        brpc::Controller controller;
        controller.http_request().uri() = kLegacyCalculateUri;
        controller.http_request().set_method(brpc::HTTP_METHOD_POST);
        controller.http_request().set_content_type("application/json");
        controller.request_attachment().append(requestBody);
        channel.CallMethod(nullptr, &controller, nullptr, nullptr, nullptr);
        return std::make_pair(controller.http_response().status_code(),
                              nlohmann::json::parse(controller.response_attachment().to_string()));
    };

    const auto flatPayloadResponse = sendLegacyCalculate(R"({"id":7,"freq":[100,200]})");
    EXPECT_EQ(flatPayloadResponse.first, brpc::HTTP_STATUS_BAD_REQUEST);
    EXPECT_EQ(flatPayloadResponse.second.at("code"), 1001);

    const auto invalidIdResponse = sendLegacyCalculate(R"({"id":0,"input_payload":{"freq":[100,200]}})");
    EXPECT_EQ(invalidIdResponse.first, brpc::HTTP_STATUS_BAD_REQUEST);
    EXPECT_EQ(invalidIdResponse.second.at("code"), 1001);

    const auto invalidPayloadResponse = sendLegacyCalculate(R"({"id":7,"input_payload":[100,200]})");
    EXPECT_EQ(invalidPayloadResponse.first, brpc::HTTP_STATUS_BAD_REQUEST);
    EXPECT_EQ(invalidPayloadResponse.second.at("code"), 1001);

    const auto unavailablePluginResponse = sendLegacyCalculate(R"({"id":7,"input_payload":{"freq":[100,200]}})");
    EXPECT_EQ(unavailablePluginResponse.first, brpc::HTTP_STATUS_NOT_FOUND);
    EXPECT_EQ(unavailablePluginResponse.second.at("code"), 1002);

    app.Stop();
}

// ==================== Query tests ====================

TEST(MasterHttpServiceTest, QueryJob_Get)
{
    const int port = dcp::test::AllocateAvailablePort();
    const int workerControlPort = dcp::test::AllocateAvailablePort();
    const int workerPort = dcp::test::AllocateAvailablePort();
    if (port <= 0 || workerControlPort <= 0 || workerPort <= 0)
        GTEST_SKIP();

    dcp::MasterAppOptions masterOpts;
    masterOpts.port = port;
    masterOpts.workerControlPort = workerControlPort;
    dcp::MasterApp app(masterOpts);
    ASSERT_TRUE(app.Start());
    dcp::test::RouteWorkerTestServer worker(workerPort, workerControlPort);
    ASSERT_TRUE(worker.Start());

    brpc::Channel ch;
    brpc::ChannelOptions opts;
    opts.protocol = "http";
    ASSERT_EQ(ch.Init("127.0.0.1", port, &opts), 0);

    // 先提交作业
    brpc::Controller submitCntl;
    submitCntl.http_request().uri() = kSubmitUri;
    submitCntl.http_request().set_method(brpc::HTTP_METHOD_POST);
    submitCntl.http_request().set_content_type("application/json");
    submitCntl.request_attachment().append(kMinimalBhcPayload);

    ch.CallMethod(nullptr, &submitCntl, nullptr, nullptr, nullptr);
    ASSERT_FALSE(submitCntl.Failed()) << submitCntl.ErrorText();

    std::string jobId;
    const std::string submitBody = submitCntl.response_attachment().to_string();
    ASSERT_TRUE(ExtractJsonStringValue(submitBody, "job_id", &jobId));

    // 查询作业
    brpc::Controller queryCntl;
    queryCntl.http_request().uri() = "/api/dcp/v1/jobs/status?job_id=" + jobId;
    queryCntl.http_request().set_method(brpc::HTTP_METHOD_GET);
    ch.CallMethod(nullptr, &queryCntl, nullptr, nullptr, nullptr);
    ASSERT_FALSE(queryCntl.Failed()) << queryCntl.ErrorText();

    const std::string queryBody = queryCntl.response_attachment().to_string();
    EXPECT_NE(queryBody.find(jobId), std::string::npos);

    app.Stop();
}

TEST(MasterHttpServiceTest, QueryJob_ByPath)
{
    const int port = dcp::test::AllocateAvailablePort();
    const int workerControlPort = dcp::test::AllocateAvailablePort();
    const int workerPort = dcp::test::AllocateAvailablePort();
    if (port <= 0 || workerControlPort <= 0 || workerPort <= 0)
        GTEST_SKIP();

    dcp::MasterAppOptions masterOpts;
    masterOpts.port = port;
    masterOpts.workerControlPort = workerControlPort;
    dcp::MasterApp app(masterOpts);
    ASSERT_TRUE(app.Start());
    dcp::test::RouteWorkerTestServer worker(workerPort, workerControlPort);
    ASSERT_TRUE(worker.Start());

    brpc::Channel ch;
    brpc::ChannelOptions opts;
    opts.protocol = "http";
    ASSERT_EQ(ch.Init("127.0.0.1", port, &opts), 0);

    // 先提交作业
    brpc::Controller submitCntl;
    submitCntl.http_request().uri() = kSubmitUri;
    submitCntl.http_request().set_method(brpc::HTTP_METHOD_POST);
    submitCntl.http_request().set_content_type("application/json");
    submitCntl.request_attachment().append(kMinimalBhcPayload);

    ch.CallMethod(nullptr, &submitCntl, nullptr, nullptr, nullptr);
    ASSERT_FALSE(submitCntl.Failed()) << submitCntl.ErrorText();

    std::string jobId;
    const std::string submitBody = submitCntl.response_attachment().to_string();
    ASSERT_TRUE(ExtractJsonStringValue(submitBody, "job_id", &jobId));

    // 通过路径形式查询作业（/api/dcp/v1/jobs/{job_id}）
    brpc::Controller queryCntl;
    queryCntl.http_request().uri() = "/api/dcp/v1/jobs/" + jobId;
    queryCntl.http_request().set_method(brpc::HTTP_METHOD_GET);
    ch.CallMethod(nullptr, &queryCntl, nullptr, nullptr, nullptr);
    ASSERT_FALSE(queryCntl.Failed()) << queryCntl.ErrorText();
    ASSERT_EQ(200, queryCntl.http_response().status_code());

    const auto queryJson = nlohmann::json::parse(queryCntl.response_attachment().to_string());
    EXPECT_EQ(jobId, queryJson.at("job_id").get<std::string>());
    EXPECT_EQ("查询成功", queryJson.at("message").get<std::string>());
    EXPECT_TRUE(queryJson.at("found").get<bool>());
    EXPECT_TRUE(queryJson.contains("status"));

    app.Stop();
}

TEST(MasterHttpServiceTest, QueryJob_ExposesStableJobErrorCode)
{
    const int port = dcp::test::AllocateAvailablePort();
    const int workerControlPort = dcp::test::AllocateAvailablePort();
    if (port <= 0 || workerControlPort <= 0)
        GTEST_SKIP();

    dcp::MasterAppOptions masterOpts;
    masterOpts.port = port;
    masterOpts.workerControlPort = workerControlPort;
    dcp::MasterApp app(masterOpts);
    ASSERT_TRUE(app.Start());
    // 故意不注册任何 Worker：异步作业必然以 kNotFound 终态结束

    brpc::Channel ch;
    brpc::ChannelOptions opts;
    opts.protocol = "http";
    ASSERT_EQ(ch.Init("127.0.0.1", port, &opts), 0);

    brpc::Controller submitCntl;
    submitCntl.http_request().uri() = kSubmitUri;
    submitCntl.http_request().set_method(brpc::HTTP_METHOD_POST);
    submitCntl.http_request().set_content_type("application/json");
    submitCntl.request_attachment().append(kMinimalBhcPayload);
    ch.CallMethod(nullptr, &submitCntl, nullptr, nullptr, nullptr);
    ASSERT_FALSE(submitCntl.Failed()) << submitCntl.ErrorText();

    std::string jobId;
    ASSERT_TRUE(ExtractJsonStringValue(submitCntl.response_attachment().to_string(), "job_id", &jobId));

    // 轮询至终态：job_error_code 仅终态携带（Pending/Running 为缺席，
    // 该不变量由 JobTableTest.PendingAndRunningCarryNoTerminalCode 在单元层覆盖）
    nlohmann::json queryJson;
    for (int attempt = 0; attempt < 500; ++attempt) {
        brpc::Controller queryCntl;
        queryCntl.http_request().uri() = "/api/dcp/v1/jobs/" + jobId;
        queryCntl.http_request().set_method(brpc::HTTP_METHOD_GET);
        ch.CallMethod(nullptr, &queryCntl, nullptr, nullptr, nullptr);
        ASSERT_FALSE(queryCntl.Failed()) << queryCntl.ErrorText();
        ASSERT_EQ(200, queryCntl.http_response().status_code());
        queryJson = nlohmann::json::parse(queryCntl.response_attachment().to_string());
        if (queryJson.contains("job_error_code")) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }

    // 查询本身成功（HTTP 200）与 Job 执行失败必须分开表达；
    // 客户端按稳定机器可读码分支，不靠解析自然语言文案
    ASSERT_TRUE(queryJson.contains("job_error_code"));
    EXPECT_EQ("NOT_FOUND", queryJson.at("job_error_code").get<std::string>());
    EXPECT_EQ("FAILED", queryJson.at("status").get<std::string>());
    EXPECT_FALSE(queryJson.at("error_message").get<std::string>().empty());

    app.Stop();
}

TEST(MasterHttpServiceTest, QueryJob_NotFound)
{
    const int port = dcp::test::AllocateAvailablePort();
    if (port <= 0)
        GTEST_SKIP();

    dcp::MasterAppOptions masterOpts;
    masterOpts.port = port;
    dcp::MasterApp app(masterOpts);
    ASSERT_TRUE(app.Start());

    brpc::Channel ch;
    brpc::ChannelOptions opts;
    opts.protocol = "http";
    ASSERT_EQ(ch.Init("127.0.0.1", port, &opts), 0);

    brpc::Controller cntl;
    cntl.http_request().uri() = "/api/dcp/v1/jobs/status?job_id=nonexistentjobid123";
    cntl.http_request().set_method(brpc::HTTP_METHOD_GET);
    ch.CallMethod(nullptr, &cntl, nullptr, nullptr, nullptr);

    ASSERT_TRUE(cntl.Failed()) << "expected nonexistent job to return error";
    ASSERT_EQ(cntl.http_response().status_code(), 404);

    app.Stop();
}

TEST(MasterHttpServiceTest, QueryJob_InvalidJsonReturnsErrorBody)
{
    dcp::JobRegistry jobRegistry;
    dcp::RuntimeDb runtimeDb(
        dcp::RuntimeDbOptions{"/tmp/dcp_test_http_gateway_" + std::to_string(getpid()) + ".db", "master"});
    runtimeDb.Initialize(getpid());
    dcp::WorkerService workerService({}, runtimeDb);
    dcp::JobExecutionPort port;
    port.calculate = dcp::test::InlineExecution(
        [](const dcp::WorkerDispatchTarget&, const dcp::execution_contract::ExecutionCommand&) {
            return dcp::execution_contract::ExecutionOutcome::Succeeded("{}");
        });
    dcp::JobService jobService(jobRegistry, workerService, port);
    // 必须 Start 开放准入闸门：否则 Calculate 在闸门前就被拒为 kUnavailable（映射 503/2002），
    // 会使期望 503 的用例**假通过**而实际未验证任何映射逻辑
    ASSERT_TRUE(jobService.Start());
    dcp::HttpGateway gateway(workerService, jobService);

    dcp::GatewayHttpRequest request;
    request.method = "GET";
    request.path = "/api/dcp/v1/jobs/status";
    request.query = "job_id=job-a";
    request.body = "{";

    const dcp::GatewayHttpResponse response = gateway.Handle(request);

    ASSERT_EQ(400, response.status);
    ASSERT_FALSE(response.body.empty());
    const auto responseJson = nlohmann::json::parse(response.body);
    EXPECT_EQ(1001, responseJson.at("code"));
    EXPECT_EQ("HTTP 请求体不是有效 JSON", responseJson.at("message"));
}

TEST(MasterHttpServiceTest, CalculateTransportFailureMapsToUnavailableThroughJobService)
{
    dcp::JobRegistry jobRegistry;
    dcp::RuntimeDb runtimeDb(
        dcp::RuntimeDbOptions{"/tmp/dcp_test_http_gateway_transport_" + std::to_string(getpid()) + ".db", "master"});
    runtimeDb.Initialize(getpid());
    dcp::WorkerService workerService({}, runtimeDb);
    ASSERT_TRUE(workerService.RegisterWorkerV2("worker-a", "instance-a", 1).accepted);
    dcp::WorkerPluginReport report;
    report.session = {"worker-a", "instance-a"};
    report.plugins.push_back({dcp::PluginKey{dcp::PluginType::kModel, "", 7}, "测试模型"});
    ASSERT_TRUE(workerService.ApplyPluginReport(report).accepted);
    dcp::JobExecutionPort port;
    port.calculate = dcp::test::InlineExecution(
        [](const dcp::WorkerDispatchTarget&, const dcp::execution_contract::ExecutionCommand&) {
            return dcp::execution_contract::ExecutionOutcome::Failed(
                dcp::execution_contract::ExecutionCode::kTransportFailure, "传输失败");
        });
    dcp::JobService jobService(jobRegistry, workerService, std::move(port));
    // 必须 Start 开放准入闸门：否则 Calculate 在闸门前就被拒为 kUnavailable（映射 503/2002），
    // 会使期望 503 的用例**假通过**而实际未验证任何映射逻辑
    ASSERT_TRUE(jobService.Start());
    dcp::HttpGateway gateway(workerService, jobService);

    dcp::GatewayHttpRequest request;
    request.method = "POST";
    request.path = "/api/dcp/v1/plugins/model/7/calculate";
    request.body = "{}";

    const dcp::GatewayHttpResponse response = gateway.Handle(request);

    EXPECT_EQ(503, response.status);
    const auto responseJson = nlohmann::json::parse(response.body);
    EXPECT_EQ(2002, responseJson.at("code"));
}

TEST(MasterHttpServiceTest, Calculate_LegacyDuplicateIdReturnsConflict)
{
    dcp::JobRegistry jobRegistry;
    dcp::RuntimeDb runtimeDb(
        dcp::RuntimeDbOptions{"/tmp/dcp_test_http_gateway_conflict_" + std::to_string(getpid()) + ".db", "master"});
    runtimeDb.Initialize(getpid());
    dcp::WorkerService workerService({}, runtimeDb);
    ASSERT_TRUE(workerService.RegisterWorkerV2("worker-a", "instance-a", 1).accepted);
    ASSERT_TRUE(workerService.RegisterWorkerV2("worker-b", "instance-b", 1).accepted);
    // 同一 plugin_id 出现在两个不同 route_key（model/7 与 model/acoustic/7）下，构成歧义
    dcp::WorkerPluginReport reportA;
    reportA.session = {"worker-a", "instance-a"};
    reportA.plugins.push_back({dcp::PluginKey{dcp::PluginType::kModel, "", 7}, "测试模型"});
    ASSERT_TRUE(workerService.ApplyPluginReport(reportA).accepted);
    dcp::WorkerPluginReport reportB;
    reportB.session = {"worker-b", "instance-b"};
    reportB.plugins.push_back({dcp::PluginKey{dcp::PluginType::kModel, "acoustic", 7}, "测试声学模型"});
    ASSERT_TRUE(workerService.ApplyPluginReport(reportB).accepted);
    dcp::JobExecutionPort port;
    port.calculate = dcp::test::InlineExecution(
        [](const dcp::WorkerDispatchTarget&, const dcp::execution_contract::ExecutionCommand&) {
            return dcp::execution_contract::ExecutionOutcome::Succeeded("{}");
        });
    dcp::JobService jobService(jobRegistry, workerService, std::move(port));
    // 必须 Start 开放准入闸门：否则 Calculate 在闸门前就被拒为 kUnavailable（映射 503/2002），
    // 会使期望 503 的用例**假通过**而实际未验证任何映射逻辑
    ASSERT_TRUE(jobService.Start());
    dcp::HttpGateway gateway(workerService, jobService);

    dcp::GatewayHttpRequest request;
    request.method = "POST";
    request.path = "/api/dcp/v1/jobs/calculate";
    request.body = R"({"id":7,"input_payload":{"freq":[100,200]}})";

    const dcp::GatewayHttpResponse response = gateway.Handle(request);

    EXPECT_EQ(409, response.status);
    const auto responseJson = nlohmann::json::parse(response.body);
    EXPECT_EQ(1003, responseJson.at("code"));
}

TEST(MasterHttpServiceTest, Calculate_InvalidRouteKeyInPath)
{
    dcp::JobRegistry jobRegistry;
    dcp::RuntimeDb runtimeDb(
        dcp::RuntimeDbOptions{"/tmp/dcp_test_http_gateway_routekey_" + std::to_string(getpid()) + ".db", "master"});
    runtimeDb.Initialize(getpid());
    dcp::WorkerService workerService({}, runtimeDb);
    dcp::JobExecutionPort port;
    port.calculate = dcp::test::InlineExecution(
        [](const dcp::WorkerDispatchTarget&, const dcp::execution_contract::ExecutionCommand&) {
            return dcp::execution_contract::ExecutionOutcome::Succeeded("{}");
        });
    dcp::JobService jobService(jobRegistry, workerService, port);
    // 必须 Start 开放准入闸门：否则 Calculate 在闸门前就被拒为 kUnavailable（映射 503/2002），
    // 会使期望 503 的用例**假通过**而实际未验证任何映射逻辑
    ASSERT_TRUE(jobService.Start());
    dcp::HttpGateway gateway(workerService, jobService);

    dcp::GatewayHttpRequest request;
    request.method = "POST";
    request.path = "/api/dcp/v1/plugins/INVALID/calculate";
    request.body = "{}";

    const dcp::GatewayHttpResponse response = gateway.Handle(request);

    EXPECT_EQ(400, response.status);
    const auto responseJson = nlohmann::json::parse(response.body);
    EXPECT_EQ(1001, responseJson.at("code"));
    EXPECT_EQ("URL 中的 route_key 无效", responseJson.at("message"));
}

TEST(MasterHttpServiceTest, Calculate_SuccessDataIsForwardedWithoutRewriting)
{
    dcp::JobRegistry jobRegistry;
    dcp::RuntimeDb runtimeDb(
        dcp::RuntimeDbOptions{"/tmp/dcp_test_http_gateway_result_" + std::to_string(getpid()) + ".db", "master"});
    runtimeDb.Initialize(getpid());
    dcp::WorkerService workerService({}, runtimeDb);
    ASSERT_TRUE(workerService.RegisterWorkerV2("worker-a", "instance-a", 1).accepted);
    dcp::WorkerPluginReport report;
    report.session = {"worker-a", "instance-a"};
    report.plugins.push_back({dcp::PluginKey{dcp::PluginType::kModel, "", 7}, "测试模型"});
    ASSERT_TRUE(workerService.ApplyPluginReport(report).accepted);
    std::string resultText = "not-a-json";
    dcp::JobExecutionPort port;
    port.calculate = dcp::test::InlineExecution(
        [&resultText](const dcp::WorkerDispatchTarget&, const dcp::execution_contract::ExecutionCommand&) {
            return dcp::execution_contract::ExecutionOutcome::Succeeded(resultText, "计算成功");
        });
    dcp::JobService jobService(jobRegistry, workerService, std::move(port));
    ASSERT_TRUE(jobService.Start());
    dcp::HttpGateway gateway(workerService, jobService);

    dcp::GatewayHttpRequest request;
    request.method = "POST";
    request.path = "/api/dcp/v1/plugins/model/7/calculate";
    request.body = "{}";

    const dcp::GatewayHttpResponse response = gateway.Handle(request);

    EXPECT_EQ(200, response.status);
    EXPECT_EQ("application/json", response.contentType);
    EXPECT_EQ(resultText, response.body);

    resultText.clear();
    const dcp::GatewayHttpResponse emptyResponse = gateway.Handle(request);
    EXPECT_EQ(200, emptyResponse.status);
    EXPECT_EQ("application/json", emptyResponse.contentType);
    EXPECT_TRUE(emptyResponse.body.empty());
}

TEST(MasterHttpServiceTest, Calculate_ValidObjectResultReturnsBareResult)
{
    dcp::JobRegistry jobRegistry;
    dcp::RuntimeDb runtimeDb(
        dcp::RuntimeDbOptions{"/tmp/dcp_test_http_gateway_result_ok_" + std::to_string(getpid()) + ".db", "master"});
    runtimeDb.Initialize(getpid());
    dcp::WorkerService workerService({}, runtimeDb);
    ASSERT_TRUE(workerService.RegisterWorkerV2("worker-a", "instance-a", 1).accepted);
    dcp::WorkerPluginReport report;
    report.session = {"worker-a", "instance-a"};
    report.plugins.push_back({dcp::PluginKey{dcp::PluginType::kModel, "", 7}, "测试模型"});
    ASSERT_TRUE(workerService.ApplyPluginReport(report).accepted);
    dcp::JobExecutionPort port;
    port.calculate = dcp::test::InlineExecution(
        [](const dcp::WorkerDispatchTarget&, const dcp::execution_contract::ExecutionCommand&) {
            return dcp::execution_contract::ExecutionOutcome::Succeeded(R"({ "value" : 42 })", "计算成功");
        });
    dcp::JobService jobService(jobRegistry, workerService, std::move(port));
    // 必须 Start 开放准入闸门：否则 Calculate 在闸门前就被拒为 kUnavailable（映射 503/2002），
    // 会使期望 503 的用例**假通过**而实际未验证任何映射逻辑
    ASSERT_TRUE(jobService.Start());
    dcp::HttpGateway gateway(workerService, jobService);

    dcp::GatewayHttpRequest request;
    request.method = "POST";
    request.path = "/api/dcp/v1/plugins/model/7/calculate";
    request.body = "{}";

    const dcp::GatewayHttpResponse response = gateway.Handle(request);

    // 新契约：成功响应 body 直接是结果 JSON 原文（无 status/result 信封）
    EXPECT_EQ(200, response.status);
    EXPECT_EQ("application/json", response.contentType);
    EXPECT_EQ(R"({ "value" : 42 })", response.body);
    const auto responseJson = nlohmann::json::parse(response.body);
    EXPECT_FALSE(responseJson.contains("status"));
    EXPECT_FALSE(responseJson.contains("result"));
    EXPECT_FALSE(responseJson.contains("code"));
    EXPECT_EQ(42, responseJson.at("value").get<int>());
}

TEST(MasterHttpServiceTest, Calculate_FailureCarriesResultAndMapsTo500)
{
    dcp::JobRegistry jobRegistry;
    dcp::RuntimeDb runtimeDb(
        dcp::RuntimeDbOptions{"/tmp/dcp_test_http_gateway_fail_result_" + std::to_string(getpid()) + ".db", "master"});
    runtimeDb.Initialize(getpid());
    dcp::WorkerService workerService({}, runtimeDb);
    ASSERT_TRUE(workerService.RegisterWorkerV2("worker-a", "instance-a", 1).accepted);
    dcp::WorkerPluginReport report;
    report.session = {"worker-a", "instance-a"};
    report.plugins.push_back({dcp::PluginKey{dcp::PluginType::kModel, "", 7}, "测试模型"});
    ASSERT_TRUE(workerService.ApplyPluginReport(report).accepted);
    dcp::JobExecutionPort port;
    port.calculate = dcp::test::InlineExecution(
        [](const dcp::WorkerDispatchTarget&, const dcp::execution_contract::ExecutionCommand&) {
            return dcp::execution_contract::ExecutionOutcome::Failed(
                dcp::execution_contract::ExecutionCode::kExecutionFailed, "算法返回错误码 3", R"({"converged":false})");
        });
    dcp::JobService jobService(jobRegistry, workerService, std::move(port));
    ASSERT_TRUE(jobService.Start());
    dcp::HttpGateway gateway(workerService, jobService);

    dcp::GatewayHttpRequest request;
    request.method = "POST";
    request.path = "/api/dcp/v1/plugins/model/7/calculate";
    request.body = "{}";

    const dcp::GatewayHttpResponse response = gateway.Handle(request);

    // 模型计算失败：HTTP 500 + code=2004 + message + 失败结果并入 result 成员
    EXPECT_EQ(500, response.status);
    const auto responseJson = nlohmann::json::parse(response.body);
    EXPECT_EQ(2004, responseJson.at("code"));
    EXPECT_EQ("算法返回错误码 3", responseJson.at("message"));
    ASSERT_TRUE(responseJson.contains("result"));
    EXPECT_FALSE(responseJson.at("result").at("converged").get<bool>());
}

// ==================== ListPlugins tests ====================

TEST(MasterHttpServiceTest, ListPlugins_Empty)
{
    const int port = dcp::test::AllocateAvailablePort();
    if (port <= 0)
        GTEST_SKIP();

    dcp::MasterAppOptions masterOpts;
    masterOpts.port = port;
    dcp::MasterApp app(masterOpts);
    ASSERT_TRUE(app.Start());

    brpc::Channel ch;
    brpc::ChannelOptions opts;
    opts.protocol = "http";
    ASSERT_EQ(ch.Init("127.0.0.1", port, &opts), 0);

    brpc::Controller cntl;
    cntl.http_request().uri() = "/api/dcp/v1/plugins";
    cntl.http_request().set_method(brpc::HTTP_METHOD_GET);
    cntl.http_request().SetHeader("Accept", "application/json");
    ch.CallMethod(nullptr, &cntl, nullptr, nullptr, nullptr);
    ASSERT_FALSE(cntl.Failed()) << cntl.ErrorText();
    ASSERT_EQ(200, cntl.http_response().status_code());

    const nlohmann::json body = nlohmann::json::parse(cntl.response_attachment().to_string());
    // protobuf JSON 默认省略空 repeated 字段
    EXPECT_FALSE(body.contains("plugins")) << body.dump();

    app.Stop();
}

TEST(MasterHttpServiceTest, ListPlugins_Get)
{
    const int port = dcp::test::AllocateAvailablePort();
    const int workerControlPort = dcp::test::AllocateAvailablePort();
    const int workerPort = dcp::test::AllocateAvailablePort();
    if (port <= 0 || workerControlPort <= 0 || workerPort <= 0)
        GTEST_SKIP() << "cannot allocate loopback port";

    dcp::MasterAppOptions masterOpts;
    masterOpts.port = port;
    masterOpts.workerControlPort = workerControlPort;
    dcp::MasterApp app(masterOpts);
    ASSERT_TRUE(app.Start());
    dcp::test::RouteWorkerTestServer worker(workerPort, workerControlPort);
    ASSERT_TRUE(worker.Start());

    brpc::Channel ch;
    brpc::ChannelOptions opts;
    opts.protocol = "http";
    ASSERT_EQ(ch.Init("127.0.0.1", port, &opts), 0);

    brpc::Controller cntl;
    cntl.http_request().uri() = "/api/dcp/v1/plugins";
    cntl.http_request().set_method(brpc::HTTP_METHOD_GET);
    cntl.http_request().SetHeader("Accept", "application/json");
    ch.CallMethod(nullptr, &cntl, nullptr, nullptr, nullptr);
    ASSERT_FALSE(cntl.Failed()) << cntl.ErrorText();
    ASSERT_EQ(200, cntl.http_response().status_code());

    const nlohmann::json body = nlohmann::json::parse(cntl.response_attachment().to_string());
    // /plugins JSON golden：id 为字符串，type 为枚举名，空 subtype 省略
    ASSERT_TRUE(body.contains("plugins")) << body.dump();
    ASSERT_EQ(1U, body["plugins"].size());
    const auto& plugin = body["plugins"][0];
    EXPECT_EQ("1", plugin.at("id").get<std::string>());
    EXPECT_EQ("MODEL", plugin.at("type").get<std::string>());
    EXPECT_FALSE(plugin.contains("subtype")) << plugin.dump();
    EXPECT_EQ("测试模型", plugin.at("name").get<std::string>());
    EXPECT_EQ(3U, plugin.size());

    app.Stop();
}

TEST(MasterHttpServiceTest, ListPlugins_SubtypeAndHostTypeGolden)
{
    dcp::JobRegistry jobRegistry;
    dcp::RuntimeDb runtimeDb(
        dcp::RuntimeDbOptions{"/tmp/dcp_test_http_gateway_list_plugins_" + std::to_string(getpid()) + ".db", "master"});
    runtimeDb.Initialize(getpid());
    dcp::WorkerService workerService({}, runtimeDb);
    ASSERT_TRUE(workerService.RegisterWorkerV2("worker-a", "instance-a", 1).accepted);
    dcp::WorkerPluginReport report;
    report.session = {"worker-a", "instance-a"};
    report.plugins.push_back({dcp::PluginKey{dcp::PluginType::kModel, "acoustic", 7}, "测试声学模型"});
    report.plugins.push_back({dcp::PluginKey{dcp::PluginType::kHost, "", 3}, "测试 Host 插件"});
    ASSERT_TRUE(workerService.ApplyPluginReport(report).accepted);
    dcp::JobExecutionPort port;
    port.calculate = dcp::test::InlineExecution(
        [](const dcp::WorkerDispatchTarget&, const dcp::execution_contract::ExecutionCommand&) {
            return dcp::execution_contract::ExecutionOutcome::Succeeded("{}");
        });
    dcp::JobService jobService(jobRegistry, workerService, std::move(port));
    // 必须 Start 开放准入闸门：否则 Calculate 在闸门前就被拒为 kUnavailable（映射 503/2002），
    // 会使期望 503 的用例**假通过**而实际未验证任何映射逻辑
    ASSERT_TRUE(jobService.Start());
    dcp::HttpGateway gateway(workerService, jobService);

    dcp::GatewayHttpRequest request;
    request.method = "GET";
    request.path = "/api/dcp/v1/plugins";

    const dcp::GatewayHttpResponse response = gateway.Handle(request);

    EXPECT_EQ(200, response.status);
    const auto responseJson = nlohmann::json::parse(response.body);
    ASSERT_TRUE(responseJson.contains("plugins")) << response.body;
    ASSERT_EQ(2U, responseJson["plugins"].size());

    // subtype 非空时输出 "subtype":"<值>" 字符串字段，条目恰 4 键
    const auto modelIt = std::find_if(responseJson["plugins"].begin(), responseJson["plugins"].end(),
                                      [](const nlohmann::json& plugin) { return plugin.value("id", "") == "7"; });
    ASSERT_NE(responseJson["plugins"].end(), modelIt) << response.body;
    EXPECT_EQ("MODEL", modelIt->at("type").get<std::string>());
    EXPECT_EQ("acoustic", modelIt->at("subtype").get<std::string>());
    EXPECT_EQ("测试声学模型", modelIt->at("name").get<std::string>());
    EXPECT_EQ(4U, modelIt->size());

    // type=HOST 输出 "type":"HOST"，空 subtype 省略，条目恰 3 键
    const auto hostIt = std::find_if(responseJson["plugins"].begin(), responseJson["plugins"].end(),
                                     [](const nlohmann::json& plugin) { return plugin.value("id", "") == "3"; });
    ASSERT_NE(responseJson["plugins"].end(), hostIt) << response.body;
    EXPECT_EQ("HOST", hostIt->at("type").get<std::string>());
    EXPECT_EQ("测试 Host 插件", hostIt->at("name").get<std::string>());
    EXPECT_FALSE(hostIt->contains("subtype")) << hostIt->dump();
    EXPECT_EQ(3U, hostIt->size());
}

TEST(MasterHttpServiceTest, ListPlugins_DeduplicateSamePluginKeyAcrossWorkers)
{
    const int port = dcp::test::AllocateAvailablePort();
    const int workerControlPort = dcp::test::AllocateAvailablePort();
    const int workerPortA = dcp::test::AllocateAvailablePort();
    const int workerPortB = dcp::test::AllocateAvailablePort();
    if (port <= 0 || workerControlPort <= 0 || workerPortA <= 0 || workerPortB <= 0)
        GTEST_SKIP() << "cannot allocate loopback port";

    dcp::MasterAppOptions masterOpts;
    masterOpts.port = port;
    masterOpts.workerControlPort = workerControlPort;
    dcp::MasterApp app(masterOpts);
    ASSERT_TRUE(app.Start());
    dcp::test::RouteWorkerTestServer workerA(workerPortA, workerControlPort);
    dcp::test::RouteWorkerTestServer workerB(workerPortB, workerControlPort);
    ASSERT_TRUE(workerA.Start(1));
    ASSERT_TRUE(workerB.Start(1));

    brpc::Channel ch;
    brpc::ChannelOptions opts;
    opts.protocol = "http";
    ASSERT_EQ(ch.Init("127.0.0.1", port, &opts), 0);

    brpc::Controller cntl;
    cntl.http_request().uri() = "/api/dcp/v1/plugins";
    cntl.http_request().set_method(brpc::HTTP_METHOD_GET);
    cntl.http_request().SetHeader("Accept", "application/json");
    ch.CallMethod(nullptr, &cntl, nullptr, nullptr, nullptr);
    ASSERT_FALSE(cntl.Failed()) << cntl.ErrorText();
    ASSERT_EQ(200, cntl.http_response().status_code());

    const nlohmann::json body = nlohmann::json::parse(cntl.response_attachment().to_string());
    // 同 PluginKey 跨 Worker 去重，且名称一致时只保留一条
    ASSERT_TRUE(body.contains("plugins")) << body.dump();
    ASSERT_EQ(1U, body["plugins"].size());
    EXPECT_EQ("1", body["plugins"][0].at("id").get<std::string>());
    EXPECT_EQ("MODEL", body["plugins"][0].at("type").get<std::string>());

    app.Stop();
}

// ==================== HTTP error mapping ====================

TEST(MasterHttpServiceTest, HttpErrorCodes_InvalidMethod)
{
    const int port = dcp::test::AllocateAvailablePort();
    if (port <= 0)
        GTEST_SKIP();

    dcp::MasterAppOptions masterOpts;
    masterOpts.port = port;
    dcp::MasterApp app(masterOpts);
    ASSERT_TRUE(app.Start());

    brpc::Channel ch;
    brpc::ChannelOptions opts;
    opts.protocol = "http";
    ASSERT_EQ(ch.Init("127.0.0.1", port, &opts), 0);

    brpc::Controller cntl;
    cntl.http_request().uri() = kSubmitUri;
    cntl.http_request().set_method(brpc::HTTP_METHOD_DELETE);
    cntl.request_attachment().append("{}");
    ch.CallMethod(nullptr, &cntl, nullptr, nullptr, nullptr);

    ASSERT_TRUE(cntl.Failed()) << "expected DELETE to be rejected";
    ASSERT_GE(cntl.http_response().status_code(), 400);

    app.Stop();
}

TEST(MasterHttpServiceTest, HttpErrorCodes_InvalidPath)
{
    const int port = dcp::test::AllocateAvailablePort();
    if (port <= 0)
        GTEST_SKIP();

    dcp::MasterAppOptions masterOpts;
    masterOpts.port = port;
    dcp::MasterApp app(masterOpts);
    ASSERT_TRUE(app.Start());

    brpc::Channel ch;
    brpc::ChannelOptions opts;
    opts.protocol = "http";
    ASSERT_EQ(ch.Init("127.0.0.1", port, &opts), 0);

    brpc::Controller cntl;
    cntl.http_request().uri() = "/api/dcp/v1/nonexistent";
    cntl.http_request().set_method(brpc::HTTP_METHOD_GET);
    ch.CallMethod(nullptr, &cntl, nullptr, nullptr, nullptr);

    ASSERT_TRUE(cntl.Failed()) << "expected nonexistent path to return error";
    ASSERT_EQ(cntl.http_response().status_code(), 404);

    app.Stop();
}
