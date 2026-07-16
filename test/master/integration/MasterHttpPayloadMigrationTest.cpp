/**
 * @file MasterHttpPayloadMigrationTest.cpp
 * @brief Master HTTP 插件载荷迁移集成测试
 */

#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <brpc/channel.h>
#include <brpc/controller.h>
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "Executor/JobExecutor.h"
#include "MasterApp.h"
#include "PortUtils.h"
#include "TestHelpers.h"

namespace dcp {
namespace {

class CapturingJobExecutor final : public JobExecutor
{
public:
    bool Execute(const dcp::plugin::v1::PluginExecuteRequest* request,
                 dcp::plugin::v1::PluginExecuteResponse* response) override
    {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_lastRequest.CopyFrom(*request);
            m_wasCalled = true;
        }
        m_requestReceived.notify_all();
        response->set_code(0);
        response->set_message("ok");
        (*response->mutable_result()->mutable_result()->mutable_fields())["accepted"].set_bool_value(true);
        return true;
    }

    std::vector<dcp::v1::PluginInfo> GetPluginsInfo() const override { return {}; }

    dcp::plugin::v1::PluginExecuteRequest GetLastRequest() const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_lastRequest;
    }

    bool WaitForRequest()
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        return m_requestReceived.wait_for(lock, std::chrono::seconds(2), [this]() { return m_wasCalled; });
    }

private:
    std::condition_variable m_requestReceived;
    mutable std::mutex m_mutex;
    bool m_wasCalled = false;
    dcp::plugin::v1::PluginExecuteRequest m_lastRequest;
};

TEST(MasterHttpPayloadMigrationTest, RawCalculateRouteForwardsOriginalBodyAndPathPluginId)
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
    auto executor = std::make_shared<CapturingJobExecutor>();
    ASSERT_TRUE(app.Start(executor));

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
    const auto capturedRequest = executor->GetLastRequest();
    EXPECT_EQ(capturedRequest.plugin_id(), "abc123def456");
    EXPECT_EQ(capturedRequest.payload_json(), rawPayload);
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
    if (httpPort <= 0 || workerControlPort <= 0) {
        GTEST_SKIP() << "无法分配回环端口";
    }

    MasterAppOptions options;
    options.port = httpPort;
    options.workerControlPort = workerControlPort;
    MasterApp app(options);
    auto executor = std::make_shared<CapturingJobExecutor>();
    ASSERT_TRUE(app.Start(executor));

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
    ASSERT_TRUE(executor->WaitForRequest());
    const auto capturedRequest = executor->GetLastRequest();
    EXPECT_EQ(capturedRequest.plugin_id(), "abc123def456");
    EXPECT_EQ(capturedRequest.payload_json(), "{}");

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
    auto executor = std::make_shared<CapturingJobExecutor>();
    ASSERT_TRUE(app.Start(executor));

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
    auto executor = std::make_shared<CapturingJobExecutor>();
    ASSERT_TRUE(app.Start(executor));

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
    if (httpPort <= 0 || workerControlPort <= 0) {
        GTEST_SKIP() << "无法分配回环端口";
    }

    MasterAppOptions options;
    options.port = httpPort;
    options.workerControlPort = workerControlPort;
    MasterApp app(options);
    auto executor = std::make_shared<CapturingJobExecutor>();
    ASSERT_TRUE(app.Start(executor));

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
    const auto capturedRequest = executor->GetLastRequest();
    EXPECT_EQ(capturedRequest.plugin_id(), "abc123def456");
    EXPECT_EQ(capturedRequest.payload_json(), "{}");

    app.Stop();
}

}  // namespace
}  // namespace dcp
