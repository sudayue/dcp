/**
 * @file MasterHttpPayloadMigrationTest.cpp
 * @brief Master HTTP 插件载荷迁移集成测试
 */

#include <chrono>
#include <string>

#include <brpc/channel.h>
#include <brpc/controller.h>
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "MasterApp.h"
#include "PortUtils.h"
#include "RouteWorkerTestServer.h"
#include "TestHelpers.h"

namespace dcp {
namespace {

TEST(MasterHttpPayloadMigrationTest, RawCalculateRouteForwardsOriginalBodyAndPathPluginId)
{
    const int httpPort = dcp::test::AllocateAvailablePort();
    const int workerControlPort = dcp::test::AllocateAvailablePort();
    const int workerPort = dcp::test::AllocateAvailablePort();
    if (httpPort <= 0 || workerControlPort <= 0 || workerPort <= 0) {
        GTEST_SKIP() << "无法分配回环端口";
    }

    MasterAppOptions options;
    options.port = httpPort;
    options.workerControlPort = workerControlPort;
    MasterApp app(options);
    ASSERT_TRUE(app.Start());
    test::RouteWorkerTestServer worker(workerPort, workerControlPort);
    ASSERT_TRUE(worker.Start("model/0", "abc123def456"));

    brpc::Channel channel;
    brpc::ChannelOptions channelOptions;
    channelOptions.protocol = "http";
    ASSERT_EQ(channel.Init("127.0.0.1", httpPort, &channelOptions), 0);

    const std::string rawPayload = R"({"value":1.00, "plugin_id":"payload-owned"})";
    brpc::Controller controller;
    controller.http_request().uri() = "/api/dcp/v1/plugins/abc123def456/jobs/calculate";
    controller.http_request().set_method(brpc::HTTP_METHOD_POST);
    controller.http_request().set_content_type("application/json");
    controller.request_attachment().append(rawPayload);

    channel.CallMethod(nullptr, &controller, nullptr, nullptr, nullptr);

    ASSERT_FALSE(controller.Failed()) << controller.ErrorText();
    EXPECT_EQ(worker.LastRouteKey(), "model/0");
    EXPECT_EQ(worker.LastPayloadJson(), rawPayload);
    const std::string responseBody = controller.response_attachment().to_string();
    const auto responseJson = nlohmann::json::parse(responseBody);
    ASSERT_TRUE(responseJson.contains("result")) << responseBody;
    ASSERT_TRUE(responseJson.at("result").is_object()) << responseBody;
    ASSERT_TRUE(responseJson.at("result").contains("accepted")) << responseBody;
    EXPECT_EQ(responseJson.at("result").at("accepted"), true);

    app.Stop();
}

TEST(MasterHttpPayloadMigrationTest, RawSubmitRouteAcceptsEmptyObject)
{
    const int httpPort = dcp::test::AllocateAvailablePort();
    const int workerControlPort = dcp::test::AllocateAvailablePort();
    const int workerPort = dcp::test::AllocateAvailablePort();
    if (httpPort <= 0 || workerControlPort <= 0 || workerPort <= 0) {
        GTEST_SKIP() << "无法分配回环端口";
    }

    MasterAppOptions options;
    options.port = httpPort;
    options.workerControlPort = workerControlPort;
    MasterApp app(options);
    ASSERT_TRUE(app.Start());
    test::RouteWorkerTestServer worker(workerPort, workerControlPort);
    ASSERT_TRUE(worker.Start("model/0", "abc123def456"));

    brpc::Channel channel;
    brpc::ChannelOptions channelOptions;
    channelOptions.protocol = "http";
    ASSERT_EQ(channel.Init("127.0.0.1", httpPort, &channelOptions), 0);

    brpc::Controller controller;
    controller.http_request().uri() = "/api/dcp/v1/plugins/abc123def456/jobs/submit";
    controller.http_request().set_method(brpc::HTTP_METHOD_POST);
    controller.http_request().set_content_type("application/json");
    controller.request_attachment().append("{}");

    channel.CallMethod(nullptr, &controller, nullptr, nullptr, nullptr);

    ASSERT_FALSE(controller.Failed()) << controller.ErrorText();
    EXPECT_EQ(worker.LastRouteKey(), "model/0");
    EXPECT_EQ(worker.LastPayloadJson(), "{}");

    const auto submitResponse = nlohmann::json::parse(controller.response_attachment().to_string());
    ASSERT_TRUE(submitResponse.contains("job_id"));

    nlohmann::json queryResponse;
    std::string queryError;
    const bool isCompleted = test::PollUntil(
        [&]() {
            brpc::Controller queryController;
            queryController.http_request().uri() =
                "/api/dcp/v1/jobs/status?job_id=" + submitResponse.at("job_id").get<std::string>();
            queryController.http_request().set_method(brpc::HTTP_METHOD_GET);
            channel.CallMethod(nullptr, &queryController, nullptr, nullptr, nullptr);
            if (queryController.Failed()) {
                queryError = queryController.ErrorText();
                return false;
            }
            queryError.clear();
            queryResponse = nlohmann::json::parse(queryController.response_attachment().to_string());
            return queryResponse.value("status", "") == "SUCCESS";
        },
        1000);

    ASSERT_TRUE(queryError.empty()) << queryError;
    ASSERT_TRUE(isCompleted);
    ASSERT_TRUE(queryResponse.at("result").is_object());
    EXPECT_EQ(queryResponse.at("result").at("accepted"), true);

    app.Stop();
}

TEST(MasterHttpPayloadMigrationTest, LegacySubmitRouteRejectsStringPayload)
{
    const int httpPort = dcp::test::AllocateAvailablePort();
    const int workerControlPort = dcp::test::AllocateAvailablePort();
    if (httpPort <= 0 || workerControlPort <= 0) {
        GTEST_SKIP() << "无法分配回环端口";
    }

    MasterAppOptions options;
    options.port = httpPort;
    options.workerControlPort = workerControlPort;
    MasterApp app(options);
    ASSERT_TRUE(app.Start());

    brpc::Channel channel;
    brpc::ChannelOptions channelOptions;
    channelOptions.protocol = "http";
    ASSERT_EQ(channel.Init("127.0.0.1", httpPort, &channelOptions), 0);

    brpc::Controller controller;
    controller.http_request().uri() = "/api/dcp/v1/jobs/submit";
    controller.http_request().set_method(brpc::HTTP_METHOD_POST);
    controller.http_request().set_content_type("application/json");
    controller.request_attachment().append(R"({"plugin_id":"abc123def456","input_payload":"{}"})");

    channel.CallMethod(nullptr, &controller, nullptr, nullptr, nullptr);

    EXPECT_TRUE(controller.Failed());
    EXPECT_EQ(controller.http_response().status_code(), brpc::HTTP_STATUS_BAD_REQUEST);

    app.Stop();
}

TEST(MasterHttpPayloadMigrationTest, RawCalculateRouteRejectsNonObjectPayload)
{
    const int httpPort = dcp::test::AllocateAvailablePort();
    const int workerControlPort = dcp::test::AllocateAvailablePort();
    if (httpPort <= 0 || workerControlPort <= 0) {
        GTEST_SKIP() << "无法分配回环端口";
    }

    MasterAppOptions options;
    options.port = httpPort;
    options.workerControlPort = workerControlPort;
    MasterApp app(options);
    ASSERT_TRUE(app.Start());

    brpc::Channel channel;
    brpc::ChannelOptions channelOptions;
    channelOptions.protocol = "http";
    ASSERT_EQ(channel.Init("127.0.0.1", httpPort, &channelOptions), 0);

    brpc::Controller controller;
    controller.http_request().uri() = "/api/dcp/v1/plugins/abc123def456/jobs/calculate";
    controller.http_request().set_method(brpc::HTTP_METHOD_POST);
    controller.http_request().set_content_type("application/json");
    controller.request_attachment().append("[]");

    channel.CallMethod(nullptr, &controller, nullptr, nullptr, nullptr);

    EXPECT_TRUE(controller.Failed());
    EXPECT_EQ(controller.http_response().status_code(), brpc::HTTP_STATUS_BAD_REQUEST);

    app.Stop();
}

TEST(MasterHttpPayloadMigrationTest, LegacyCalculateRouteAcceptsEmptyObject)
{
    const int httpPort = dcp::test::AllocateAvailablePort();
    const int workerControlPort = dcp::test::AllocateAvailablePort();
    const int workerPort = dcp::test::AllocateAvailablePort();
    if (httpPort <= 0 || workerControlPort <= 0 || workerPort <= 0) {
        GTEST_SKIP() << "无法分配回环端口";
    }

    MasterAppOptions options;
    options.port = httpPort;
    options.workerControlPort = workerControlPort;
    MasterApp app(options);
    ASSERT_TRUE(app.Start());
    test::RouteWorkerTestServer worker(workerPort, workerControlPort);
    ASSERT_TRUE(worker.Start("model/0", "abc123def456"));

    brpc::Channel channel;
    brpc::ChannelOptions channelOptions;
    channelOptions.protocol = "http";
    ASSERT_EQ(channel.Init("127.0.0.1", httpPort, &channelOptions), 0);

    brpc::Controller controller;
    controller.http_request().uri() = "/api/dcp/v1/jobs/calculate";
    controller.http_request().set_method(brpc::HTTP_METHOD_POST);
    controller.http_request().set_content_type("application/json");
    controller.request_attachment().append(R"({"plugin_id":"abc123def456","input_payload":{}})");

    channel.CallMethod(nullptr, &controller, nullptr, nullptr, nullptr);

    ASSERT_FALSE(controller.Failed()) << controller.ErrorText();
    EXPECT_EQ(worker.LastRouteKey(), "model/0");
    EXPECT_EQ(worker.LastPayloadJson(), "{}");

    app.Stop();
}

TEST(MasterHttpPayloadMigrationTest, NewMultiSegmentRouteSupportsCalculateCreateAndGet)
{
    const int httpPort = dcp::test::AllocateAvailablePort();
    const int workerControlPort = dcp::test::AllocateAvailablePort();
    const int workerPort = dcp::test::AllocateAvailablePort();
    if (httpPort <= 0 || workerControlPort <= 0 || workerPort <= 0) {
        GTEST_SKIP() << "无法分配回环端口";
    }

    MasterAppOptions options;
    options.port = httpPort;
    options.workerControlPort = workerControlPort;
    MasterApp app(options);
    ASSERT_TRUE(app.Start());
    test::RouteWorkerTestServer worker(workerPort, workerControlPort);
    ASSERT_TRUE(worker.Start("model/0", "abc123def456"));

    brpc::Channel channel;
    brpc::ChannelOptions channelOptions;
    channelOptions.protocol = "http";
    ASSERT_EQ(channel.Init("127.0.0.1", httpPort, &channelOptions), 0);

    brpc::Controller calculateController;
    calculateController.http_request().uri() = "/api/dcp/v1/plugins/model/0/calculate";
    calculateController.http_request().set_method(brpc::HTTP_METHOD_POST);
    calculateController.request_attachment().append(R"({"mode":"sync"})");
    channel.CallMethod(nullptr, &calculateController, nullptr, nullptr, nullptr);
    ASSERT_FALSE(calculateController.Failed()) << calculateController.ErrorText();
    EXPECT_EQ(worker.LastRouteKey(), "model/0");
    const auto calculateResponse = nlohmann::json::parse(calculateController.response_attachment().to_string());
    EXPECT_EQ(true, calculateResponse.at("result").at("accepted"));

    brpc::Controller submitController;
    submitController.http_request().uri() = "/api/dcp/v1/plugins/model/0/jobs";
    submitController.http_request().set_method(brpc::HTTP_METHOD_POST);
    submitController.request_attachment().append(R"({"mode":"async"})");
    channel.CallMethod(nullptr, &submitController, nullptr, nullptr, nullptr);
    ASSERT_FALSE(submitController.Failed()) << submitController.ErrorText();
    const auto submitResponse = nlohmann::json::parse(submitController.response_attachment().to_string());
    const std::string jobId = submitResponse.at("job_id").get<std::string>();

    brpc::Controller queryController;
    queryController.http_request().uri() = "/api/dcp/v1/jobs/" + jobId;
    queryController.http_request().set_method(brpc::HTTP_METHOD_GET);
    channel.CallMethod(nullptr, &queryController, nullptr, nullptr, nullptr);
    ASSERT_FALSE(queryController.Failed()) << queryController.ErrorText();
    const auto queryResponse = nlohmann::json::parse(queryController.response_attachment().to_string());
    EXPECT_EQ("SUCCESS", queryResponse.at("status"));
    EXPECT_EQ(true, queryResponse.at("result").at("accepted"));

    app.Stop();
}

}  // namespace
}  // namespace dcp
