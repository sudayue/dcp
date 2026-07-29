/**
 * @file PluginHostServiceTest.cpp
 * @brief 插件宿主异常边界与执行资源限制测试
 */

#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <brpc/controller.h>
#include <gtest/gtest.h>

#include "PluginHostService.h"
#include "plugins/PluginConstants.h"

namespace dcp {
namespace {

class TestPlugin final : public IPlugin
{
public:
    explicit TestPlugin(PluginManifest manifest) : m_manifest(std::move(manifest)) {}

    const PluginManifest& GetManifest() const override { return m_manifest; }

    std::string GetRouteKey() const override { return "host-test-plugin"; }

    int Execute(const ExecutionContext& context, ExecutionResult* result) override
    {
        if (throwOnExecute) {
            throw std::runtime_error("测试插件异常");
        }
        const int active = activeExecutions.fetch_add(1) + 1;
        int peak = peakExecutions.load();
        while (active > peak && !peakExecutions.compare_exchange_weak(peak, active)) {
        }
        {
            std::lock_guard<std::mutex> lock(requestIdsMutex);
            requestIds.push_back(context.requestId);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        result->result = output;
        activeExecutions.fetch_sub(1);
        return 0;
    }

    bool IsHealthy() const override
    {
        if (throwOnHealthCheck) {
            throw std::runtime_error("测试健康检查异常");
        }
        return true;
    }

    int Initialize() override { return 0; }

    PluginManifest m_manifest;
    std::string output = "{}";
    bool throwOnExecute = false;
    bool throwOnHealthCheck = false;
    std::atomic<int> activeExecutions{0};
    std::atomic<int> peakExecutions{0};
    std::mutex requestIdsMutex;
    std::vector<std::string> requestIds;
};

void DestroyTestPlugin(IPlugin* plugin)
{
    delete plugin;
}

PluginManifest MakeManifest()
{
    PluginManifest manifest;
    manifest.pluginVersion = "1.0";
    manifest.protocolVersion = kPluginProtocolVersion;
    manifest.algorithms = {"calculate"};
    manifest.maxConcurrency = 1;
    manifest.maxQueueDepth = 16;
    manifest.maxPayloadBytes = 8;
    manifest.maxResultSizeMb = 1;
    return manifest;
}

std::unique_ptr<PluginHostService> MakeService(TestPlugin** plugin)
{
    PluginManifest manifest = MakeManifest();
    auto* rawPlugin = new TestPlugin(manifest);
    *plugin = rawPlugin;
    std::unique_ptr<IPlugin, DestroyPluginFunc> ownedPlugin(rawPlugin, &DestroyTestPlugin);
    return std::make_unique<PluginHostService>(std::move(ownedPlugin), manifest, "instance", "digest");
}

dcp::plugin::v1::CalculateExecutionRequest MakeRequest(const std::string& payload = "{}")
{
    dcp::plugin::v1::CalculateExecutionRequest request;
    request.set_route_key("host-test-plugin");
    request.set_instance_id("instance");
    request.set_payload_json(payload);
    return request;
}

template <typename TPredicate>
bool WaitUntil(TPredicate predicate, std::chrono::milliseconds timeout)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        if (predicate()) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return predicate();
}

TEST(PluginHostServiceTest, ContainsPluginExceptions)
{
    TestPlugin* plugin = nullptr;
    auto service = MakeService(&plugin);
    plugin->throwOnExecute = true;
    const auto request = MakeRequest();
    dcp::plugin::v1::CalculateExecutionResponse response;
    service->CalculateExecution(nullptr, &request, &response, nullptr);
    EXPECT_NE(response.status().code(), dcp::v1::OPERATION_CODE_OK);
    EXPECT_EQ(response.status().message(), "插件执行异常");
}

TEST(PluginHostServiceTest, HandshakeUsesCurrentProtocolVersion)
{
    TestPlugin* plugin = nullptr;
    auto service = MakeService(&plugin);

    dcp::plugin::v1::PluginHandshakeRequest currentRequest;
    currentRequest.set_protocol_version(kPluginProtocolVersion);
    dcp::plugin::v1::PluginHandshakeResponse currentResponse;
    service->Handshake(nullptr, &currentRequest, &currentResponse, nullptr);
    EXPECT_EQ(currentResponse.status().code(), dcp::v1::OPERATION_CODE_OK);
    EXPECT_EQ(currentResponse.protocol_version(), kPluginProtocolVersion);

    dcp::plugin::v1::PluginHandshakeRequest oldRequest;
    oldRequest.set_protocol_version(kPluginProtocolVersion - 1);
    dcp::plugin::v1::PluginHandshakeResponse oldResponse;
    service->Handshake(nullptr, &oldRequest, &oldResponse, nullptr);
    EXPECT_EQ(oldResponse.status().code(), dcp::v1::OPERATION_CODE_NOT_SUPPORTED);
}

TEST(PluginHostServiceTest, ContainsHealthCheckExceptions)
{
    TestPlugin* plugin = nullptr;
    auto service = MakeService(&plugin);
    plugin->throwOnHealthCheck = true;
    dcp::plugin::v1::PluginHealthCheckRequest request;
    dcp::plugin::v1::PluginHealthCheckResponse response;
    service->HealthCheck(nullptr, &request, &response, nullptr);
    EXPECT_EQ(response.status().code(), dcp::v1::OPERATION_CODE_UNAVAILABLE);
}

TEST(PluginHostServiceTest, EnforcesPayloadAndResultLimits)
{
    TestPlugin* plugin = nullptr;
    auto service = MakeService(&plugin);
    const auto oversizedRequest = MakeRequest("123456789");
    dcp::plugin::v1::CalculateExecutionResponse payloadResponse;
    service->CalculateExecution(nullptr, &oversizedRequest, &payloadResponse, nullptr);
    EXPECT_NE(payloadResponse.status().code(), dcp::v1::OPERATION_CODE_OK);

    plugin->output.assign(1024 * 1024 + 1, 'x');
    const auto request = MakeRequest();
    dcp::plugin::v1::CalculateExecutionResponse resultResponse;
    service->CalculateExecution(nullptr, &request, &resultResponse, nullptr);
    EXPECT_NE(resultResponse.status().code(), dcp::v1::OPERATION_CODE_OK);
    EXPECT_FALSE(resultResponse.has_result());
}

TEST(PluginHostServiceTest, RejectsResultThatIsNotJsonObject)
{
    TestPlugin* plugin = nullptr;
    auto service = MakeService(&plugin);
    const auto request = MakeRequest();

    plugin->output = R"([1,2,3])";
    dcp::plugin::v1::CalculateExecutionResponse arrayResponse;
    service->CalculateExecution(nullptr, &request, &arrayResponse, nullptr);
    EXPECT_EQ(arrayResponse.status().code(), dcp::v1::OPERATION_CODE_INTERNAL_ERROR);
    EXPECT_FALSE(arrayResponse.has_result());

    plugin->output = "plain text";
    dcp::plugin::v1::CalculateExecutionResponse textResponse;
    service->CalculateExecution(nullptr, &request, &textResponse, nullptr);
    EXPECT_EQ(textResponse.status().code(), dcp::v1::OPERATION_CODE_INTERNAL_ERROR);
    EXPECT_FALSE(textResponse.has_result());

    plugin->output.clear();
    dcp::plugin::v1::CalculateExecutionResponse emptyResponse;
    service->CalculateExecution(nullptr, &request, &emptyResponse, nullptr);
    EXPECT_EQ(emptyResponse.status().code(), dcp::v1::OPERATION_CODE_INTERNAL_ERROR);
    EXPECT_FALSE(emptyResponse.has_result());
}

TEST(PluginHostServiceTest, ReturnsJsonObjectAsStruct)
{
    TestPlugin* plugin = nullptr;
    auto service = MakeService(&plugin);
    plugin->output = R"({"accepted":true,"count":2})";

    const auto request = MakeRequest();
    dcp::plugin::v1::CalculateExecutionResponse response;
    service->CalculateExecution(nullptr, &request, &response, nullptr);

    ASSERT_EQ(response.status().code(), dcp::v1::OPERATION_CODE_OK);
    ASSERT_TRUE(response.has_result());
    const auto& fields = response.result().fields();
    EXPECT_TRUE(fields.at("accepted").bool_value());
    EXPECT_EQ(fields.at("count").number_value(), 2.0);
}

TEST(PluginHostServiceTest, AssignsUniqueRequestIdToEachSynchronousExecution)
{
    TestPlugin* plugin = nullptr;
    auto service = MakeService(&plugin);
    const auto request = MakeRequest();

    dcp::plugin::v1::CalculateExecutionResponse firstResponse;
    dcp::plugin::v1::CalculateExecutionResponse secondResponse;
    service->CalculateExecution(nullptr, &request, &firstResponse, nullptr);
    service->CalculateExecution(nullptr, &request, &secondResponse, nullptr);

    ASSERT_EQ(dcp::v1::OPERATION_CODE_OK, firstResponse.status().code());
    ASSERT_EQ(dcp::v1::OPERATION_CODE_OK, secondResponse.status().code());
    ASSERT_EQ(2U, plugin->requestIds.size());
    EXPECT_NE(plugin->requestIds[0], plugin->requestIds[1]);
}

TEST(PluginHostServiceTest, DefaultConcurrencyIsSerialized)
{
    TestPlugin* plugin = nullptr;
    auto service = MakeService(&plugin);
    const auto request = MakeRequest();
    std::vector<std::thread> threads;
    std::vector<dcp::plugin::v1::CalculateExecutionResponse> responses(8);
    for (int i = 0; i < 8; ++i) {
        threads.emplace_back([&service, &request, &responses, i]() {
            service->CalculateExecution(nullptr, &request, &responses[static_cast<size_t>(i)], nullptr);
        });
    }
    for (auto& thread : threads) {
        thread.join();
    }
    EXPECT_EQ(plugin->peakExecutions.load(), 1);
}

TEST(PluginHostServiceTest, StartsAndQueriesExecutionWithMatchingInstanceId)
{
    TestPlugin* plugin = nullptr;
    auto service = MakeService(&plugin);
    plugin->output = R"({"accepted":true})";

    dcp::plugin::v1::StartExecutionRequest startRequest;
    startRequest.set_job_id("job-1");
    startRequest.set_route_key("host-test-plugin");
    startRequest.set_instance_id("instance");
    startRequest.set_payload_json("{}");
    dcp::plugin::v1::StartExecutionResponse startResponse;
    brpc::Controller startController;
    service->StartExecution(&startController, &startRequest, &startResponse, nullptr);
    EXPECT_FALSE(startController.Failed());
    ASSERT_EQ(startResponse.status().code(), dcp::v1::OPERATION_CODE_OK);

    dcp::plugin::v1::GetExecutionRequest getRequest;
    getRequest.set_job_id("job-1");
    getRequest.set_route_key("host-test-plugin");
    getRequest.set_instance_id("instance");
    ASSERT_TRUE(WaitUntil(
        [&]() {
            dcp::plugin::v1::GetExecutionResponse getResponse;
            brpc::Controller getController;
            service->GetExecution(&getController, &getRequest, &getResponse, nullptr);
            return !getController.Failed() && getResponse.state() == dcp::plugin::v1::EXECUTION_STATE_SUCCEEDED;
        },
        std::chrono::seconds(1)));
}

TEST(PluginHostServiceTest, RejectsExecutionForDifferentInstance)
{
    TestPlugin* plugin = nullptr;
    auto service = MakeService(&plugin);

    dcp::plugin::v1::StartExecutionRequest request;
    request.set_job_id("job-1");
    request.set_route_key("host-test-plugin");
    request.set_instance_id("old-instance");
    request.set_payload_json("{}");
    dcp::plugin::v1::StartExecutionResponse response;
    brpc::Controller controller;
    service->StartExecution(&controller, &request, &response, nullptr);

    EXPECT_FALSE(controller.Failed());
    EXPECT_EQ(response.status().code(), dcp::v1::OPERATION_CODE_NOT_FOUND);
}

}  // namespace
}  // namespace dcp
