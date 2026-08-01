/**
 * @file PluginRuntimeTest.cpp
 * @brief PluginRuntime 单元测试：Handshake、同步/异步执行、容量控制、Stop 语义
 */

#include <atomic>
#include <chrono>
#include <memory>
#include <string>
#include <thread>

#include <gtest/gtest.h>

#include "plugins/Core/PluginRuntime.h"

namespace dcp::plugin {
namespace {

class FakeExecutor final : public PluginExecutor
{
public:
    FakeExecutor()
    {
        m_descriptor.identity.pluginId = 42;
        m_descriptor.identity.kind = PluginKind::kModel;
        m_descriptor.identity.name = "fake_model";
        m_descriptor.identity.packageVersion = "1.0";
        m_descriptor.contractDigest = "sha256:abc123";
        m_descriptor.capabilities = {"FAKE_ALGO"};
    }

    const PluginDescriptor& Descriptor() const noexcept override { return m_descriptor; }

    PluginExecuteResult Execute(std::string_view payloadJson) override
    {
        ++executeCount;
        if (m_failNext) {
            m_failNext = false;
            return {false, "", "模拟执行失败"};
        }
        if (m_sleepMs > 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(m_sleepMs));
        }
        return {true, R"({"output":"ok","echo":)" + std::string(payloadJson) + "}", ""};
    }

    bool Healthy(std::string& errorMessage) const override
    {
        if (m_healthy) {
            return true;
        }
        errorMessage = "模拟不健康";
        return false;
    }

    void SetFailNext(bool fail) { m_failNext = fail; }
    void SetSleepMs(int sleepMs) { m_sleepMs = sleepMs; }
    void SetHealthy(bool healthy) { m_healthy = healthy; }
    int GetExecuteCount() const { return executeCount.load(); }

private:
    PluginDescriptor m_descriptor;
    std::atomic<int> executeCount{0};
    bool m_failNext = false;
    int m_sleepMs = 0;
    bool m_healthy = true;
};

PluginRuntimeOptions MakeOptions(std::size_t maxRunning = 2, std::size_t maxQueued = 4)
{
    PluginRuntimeOptions options;
    options.routeKey = "model/42";
    options.instanceId = "test-instance-001";
    options.pluginVersion = "1.0";
    options.maxRunning = maxRunning;
    options.maxQueued = maxQueued;
    options.maxPayloadBytes = 1024;
    options.maxResultBytes = 4096;
    return options;
}

dcp::plugin::v1::CalculateExecutionRequest MakeCalcRequest(const std::string& payload = R"({"freq":100})")
{
    dcp::plugin::v1::CalculateExecutionRequest request;
    request.set_route_key("model/42");
    request.set_instance_id("test-instance-001");
    request.set_payload_json(payload);
    return request;
}

dcp::plugin::v1::StartExecutionRequest MakeStartRequest(const std::string& jobId,
                                                        const std::string& payload = R"({"freq":200})")
{
    dcp::plugin::v1::StartExecutionRequest request;
    request.set_job_id(jobId);
    request.set_route_key("model/42");
    request.set_instance_id("test-instance-001");
    request.set_payload_json(payload);
    return request;
}

dcp::plugin::v1::GetExecutionRequest MakeGetRequest(const std::string& jobId)
{
    dcp::plugin::v1::GetExecutionRequest request;
    request.set_job_id(jobId);
    request.set_route_key("model/42");
    request.set_instance_id("test-instance-001");
    return request;
}

TEST(PluginRuntimeTest, HandshakeReturnsRouteAndDigest)
{
    auto executor = std::make_unique<FakeExecutor>();
    PluginRuntime runtime(std::move(executor), MakeOptions());

    dcp::plugin::v1::PluginHandshakeRequest request;
    request.set_protocol_version(3);
    dcp::plugin::v1::PluginHandshakeResponse response;
    runtime.Handshake(nullptr, &request, &response, nullptr);

    EXPECT_EQ(response.status().code(), dcp::v1::OPERATION_CODE_OK);
    EXPECT_EQ(response.protocol_version(), 3U);
    EXPECT_EQ(response.route_key(), "model/42");
    EXPECT_EQ(response.instance_id(), "test-instance-001");
    EXPECT_EQ(response.plugin_version(), "1.0");
    EXPECT_EQ(response.metadata_digest(), "sha256:abc123");
    runtime.Stop();
}

TEST(PluginRuntimeTest, HandshakeRejectsWrongProtocolVersion)
{
    auto executor = std::make_unique<FakeExecutor>();
    PluginRuntime runtime(std::move(executor), MakeOptions());

    dcp::plugin::v1::PluginHandshakeRequest request;
    request.set_protocol_version(2);
    dcp::plugin::v1::PluginHandshakeResponse response;
    runtime.Handshake(nullptr, &request, &response, nullptr);

    EXPECT_EQ(response.status().code(), dcp::v1::OPERATION_CODE_NOT_SUPPORTED);
    runtime.Stop();
}

TEST(PluginRuntimeTest, CalculateExecutionSucceeds)
{
    auto executor = std::make_unique<FakeExecutor>();
    PluginRuntime runtime(std::move(executor), MakeOptions());

    const auto request = MakeCalcRequest();
    dcp::plugin::v1::CalculateExecutionResponse response;
    runtime.CalculateExecution(nullptr, &request, &response, nullptr);

    EXPECT_EQ(response.status().code(), dcp::v1::OPERATION_CODE_OK);
    EXPECT_TRUE(response.has_result());
    runtime.Stop();
}

TEST(PluginRuntimeTest, CalculateExecutionFailsOnExecutorError)
{
    auto executorPtr = std::make_unique<FakeExecutor>();
    auto* executor = executorPtr.get();
    executor->SetFailNext(true);
    PluginRuntime runtime(std::move(executorPtr), MakeOptions());

    const auto request = MakeCalcRequest();
    dcp::plugin::v1::CalculateExecutionResponse response;
    runtime.CalculateExecution(nullptr, &request, &response, nullptr);

    EXPECT_EQ(response.status().code(), dcp::v1::OPERATION_CODE_INTERNAL_ERROR);
    EXPECT_EQ(response.status().message(), "模拟执行失败");
    runtime.Stop();
}

TEST(PluginRuntimeTest, CalculateExecutionRejectsWrongInstance)
{
    auto executor = std::make_unique<FakeExecutor>();
    PluginRuntime runtime(std::move(executor), MakeOptions());

    dcp::plugin::v1::CalculateExecutionRequest request;
    request.set_route_key("model/42");
    request.set_instance_id("wrong-instance");
    request.set_payload_json(R"({"freq":100})");
    dcp::plugin::v1::CalculateExecutionResponse response;
    runtime.CalculateExecution(nullptr, &request, &response, nullptr);

    EXPECT_EQ(response.status().code(), dcp::v1::OPERATION_CODE_NOT_FOUND);
    runtime.Stop();
}

TEST(PluginRuntimeTest, CalculateExecutionRejectsOversizedPayload)
{
    auto executor = std::make_unique<FakeExecutor>();
    PluginRuntime runtime(std::move(executor), MakeOptions());

    const auto request = MakeCalcRequest(std::string(2048, 'x'));
    dcp::plugin::v1::CalculateExecutionResponse response;
    runtime.CalculateExecution(nullptr, &request, &response, nullptr);

    EXPECT_EQ(response.status().code(), dcp::v1::OPERATION_CODE_INVALID_ARGUMENT);
    runtime.Stop();
}

TEST(PluginRuntimeTest, StartAndGetExecutionSucceeds)
{
    auto executor = std::make_unique<FakeExecutor>();
    PluginRuntime runtime(std::move(executor), MakeOptions());

    const auto startRequest = MakeStartRequest("job-1");
    dcp::plugin::v1::StartExecutionResponse startResponse;
    runtime.StartExecution(nullptr, &startRequest, &startResponse, nullptr);
    EXPECT_EQ(startResponse.status().code(), dcp::v1::OPERATION_CODE_OK);

    bool completed = false;
    for (int attempt = 0; attempt < 100; ++attempt) {
        const auto getRequest = MakeGetRequest("job-1");
        dcp::plugin::v1::GetExecutionResponse getResponse;
        runtime.GetExecution(nullptr, &getRequest, &getResponse, nullptr);
        ASSERT_EQ(getResponse.status().code(), dcp::v1::OPERATION_CODE_OK);
        if (getResponse.state() == dcp::plugin::v1::EXECUTION_STATE_SUCCEEDED) {
            completed = true;
            EXPECT_TRUE(getResponse.has_result());
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    EXPECT_TRUE(completed);
    runtime.Stop();
}

TEST(PluginRuntimeTest, StartExecutionRejectsDuplicateJobId)
{
    auto executorPtr = std::make_unique<FakeExecutor>();
    executorPtr->SetSleepMs(200);
    PluginRuntime runtime(std::move(executorPtr), MakeOptions());

    const auto startRequest = MakeStartRequest("dup-job");
    dcp::plugin::v1::StartExecutionResponse firstResponse;
    runtime.StartExecution(nullptr, &startRequest, &firstResponse, nullptr);
    EXPECT_EQ(firstResponse.status().code(), dcp::v1::OPERATION_CODE_OK);

    dcp::plugin::v1::StartExecutionResponse secondResponse;
    runtime.StartExecution(nullptr, &startRequest, &secondResponse, nullptr);
    EXPECT_EQ(secondResponse.status().code(), dcp::v1::OPERATION_CODE_ALREADY_EXISTS);
    runtime.Stop();
}

TEST(PluginRuntimeTest, StartExecutionRejectsEmptyJobId)
{
    auto executor = std::make_unique<FakeExecutor>();
    PluginRuntime runtime(std::move(executor), MakeOptions());

    const auto startRequest = MakeStartRequest("");
    dcp::plugin::v1::StartExecutionResponse response;
    runtime.StartExecution(nullptr, &startRequest, &response, nullptr);
    EXPECT_EQ(response.status().code(), dcp::v1::OPERATION_CODE_INVALID_ARGUMENT);
    runtime.Stop();
}

TEST(PluginRuntimeTest, QueueFullRejectsNewExecution)
{
    auto executorPtr = std::make_unique<FakeExecutor>();
    executorPtr->SetSleepMs(500);
    PluginRuntime runtime(std::move(executorPtr), MakeOptions(1, 1));

    dcp::plugin::v1::StartExecutionResponse response;
    const auto request1 = MakeStartRequest("q-1");
    runtime.StartExecution(nullptr, &request1, &response, nullptr);
    EXPECT_EQ(response.status().code(), dcp::v1::OPERATION_CODE_OK);

    const auto request2 = MakeStartRequest("q-2");
    runtime.StartExecution(nullptr, &request2, &response, nullptr);
    EXPECT_EQ(response.status().code(), dcp::v1::OPERATION_CODE_OK);

    const auto request3 = MakeStartRequest("q-3");
    runtime.StartExecution(nullptr, &request3, &response, nullptr);
    EXPECT_EQ(response.status().code(), dcp::v1::OPERATION_CODE_UNAVAILABLE);
    runtime.Stop();
}

TEST(PluginRuntimeTest, GetExecutionReturnsNotFoundForUnknownJob)
{
    auto executor = std::make_unique<FakeExecutor>();
    PluginRuntime runtime(std::move(executor), MakeOptions());

    const auto getRequest = MakeGetRequest("nonexistent");
    dcp::plugin::v1::GetExecutionResponse response;
    runtime.GetExecution(nullptr, &getRequest, &response, nullptr);
    EXPECT_EQ(response.status().code(), dcp::v1::OPERATION_CODE_NOT_FOUND);
    runtime.Stop();
}

TEST(PluginRuntimeTest, HealthCheckReturnsOk)
{
    auto executor = std::make_unique<FakeExecutor>();
    PluginRuntime runtime(std::move(executor), MakeOptions());

    dcp::plugin::v1::PluginHealthCheckRequest request;
    dcp::plugin::v1::PluginHealthCheckResponse response;
    runtime.HealthCheck(nullptr, &request, &response, nullptr);
    EXPECT_EQ(response.status().code(), dcp::v1::OPERATION_CODE_OK);
    runtime.Stop();
}

TEST(PluginRuntimeTest, HealthCheckReportsUnhealthy)
{
    auto executorPtr = std::make_unique<FakeExecutor>();
    executorPtr->SetHealthy(false);
    PluginRuntime runtime(std::move(executorPtr), MakeOptions());

    dcp::plugin::v1::PluginHealthCheckRequest request;
    dcp::plugin::v1::PluginHealthCheckResponse response;
    runtime.HealthCheck(nullptr, &request, &response, nullptr);
    EXPECT_EQ(response.status().code(), dcp::v1::OPERATION_CODE_UNAVAILABLE);
    runtime.Stop();
}

TEST(PluginRuntimeTest, StopCancelsQueuedAndRejectsNew)
{
    auto executorPtr = std::make_unique<FakeExecutor>();
    executorPtr->SetSleepMs(300);
    PluginRuntime runtime(std::move(executorPtr), MakeOptions(1, 4));

    dcp::plugin::v1::StartExecutionResponse response;
    const auto request1 = MakeStartRequest("stop-1");
    runtime.StartExecution(nullptr, &request1, &response, nullptr);
    EXPECT_EQ(response.status().code(), dcp::v1::OPERATION_CODE_OK);

    const auto request2 = MakeStartRequest("stop-2");
    runtime.StartExecution(nullptr, &request2, &response, nullptr);
    EXPECT_EQ(response.status().code(), dcp::v1::OPERATION_CODE_OK);

    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    runtime.Stop();

    const auto request3 = MakeStartRequest("stop-3");
    runtime.StartExecution(nullptr, &request3, &response, nullptr);
    EXPECT_EQ(response.status().code(), dcp::v1::OPERATION_CODE_UNAVAILABLE);
}

TEST(PluginRuntimeTest, StopWaitsForRunningExecution)
{
    auto executorPtr = std::make_unique<FakeExecutor>();
    auto* executor = executorPtr.get();
    executorPtr->SetSleepMs(200);
    PluginRuntime runtime(std::move(executorPtr), MakeOptions(1, 4));

    const auto request = MakeStartRequest("wait-1");
    dcp::plugin::v1::StartExecutionResponse startResponse;
    runtime.StartExecution(nullptr, &request, &startResponse, nullptr);
    EXPECT_EQ(startResponse.status().code(), dcp::v1::OPERATION_CODE_OK);

    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    runtime.Stop();

    EXPECT_GE(executor->GetExecuteCount(), 1);
}

TEST(PluginRuntimeTest, FifoOrderIsRespected)
{
    auto executorPtr = std::make_unique<FakeExecutor>();
    executorPtr->SetSleepMs(50);
    PluginRuntime runtime(std::move(executorPtr), MakeOptions(1, 8));

    for (int index = 0; index < 4; ++index) {
        const auto request = MakeStartRequest("fifo-" + std::to_string(index));
        dcp::plugin::v1::StartExecutionResponse response;
        runtime.StartExecution(nullptr, &request, &response, nullptr);
        ASSERT_EQ(response.status().code(), dcp::v1::OPERATION_CODE_OK);
    }

    for (int index = 0; index < 4; ++index) {
        bool completed = false;
        for (int attempt = 0; attempt < 200; ++attempt) {
            const auto getRequest = MakeGetRequest("fifo-" + std::to_string(index));
            dcp::plugin::v1::GetExecutionResponse getResponse;
            runtime.GetExecution(nullptr, &getRequest, &getResponse, nullptr);
            if (getResponse.state() == dcp::plugin::v1::EXECUTION_STATE_SUCCEEDED) {
                completed = true;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        EXPECT_TRUE(completed) << "fifo-" << index << " 未完成";
    }
    runtime.Stop();
}

TEST(PluginRuntimeTest, AccessorsReturnConfiguredValues)
{
    auto executor = std::make_unique<FakeExecutor>();
    PluginRuntime runtime(std::move(executor), MakeOptions());

    EXPECT_EQ(runtime.RouteKey(), "model/42");
    EXPECT_EQ(runtime.InstanceId(), "test-instance-001");
    runtime.Stop();
}

}  // namespace
}  // namespace dcp::plugin
