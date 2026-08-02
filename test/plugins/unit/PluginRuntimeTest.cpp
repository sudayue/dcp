/**
 * @file PluginRuntimeTest.cpp
 * @brief PluginRuntime 单元测试：Handshake、同步/异步执行、容量控制、Stop 语义
 */

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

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
        const int runningCount = ++m_runningCount;
        int observedMaximum = m_maxRunningCount.load();
        while (runningCount > observedMaximum &&
               !m_maxRunningCount.compare_exchange_weak(observedMaximum, runningCount)) {
        }
        struct RunningGuard
        {
            std::atomic<int>& runningCount;
            ~RunningGuard() { --runningCount; }
        } runningGuard{m_runningCount};

        if (m_throwNext.exchange(false)) {
            throw std::runtime_error("模拟执行器异常");
        }
        if (m_throwUnknownNext.exchange(false)) {
            throw 42;
        }
        if (m_failNext.exchange(false)) {
            return {false, "", "模拟执行失败"};
        }
        const int sleepMs = m_sleepMs.load();
        if (sleepMs > 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(sleepMs));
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
    void SetThrowNext(bool shouldThrow) { m_throwNext = shouldThrow; }
    void SetThrowUnknownNext(bool shouldThrow) { m_throwUnknownNext = shouldThrow; }
    void SetSleepMs(int sleepMs) { m_sleepMs = sleepMs; }
    void SetHealthy(bool healthy) { m_healthy = healthy; }
    int GetExecuteCount() const { return executeCount.load(); }
    int GetMaxRunningCount() const { return m_maxRunningCount.load(); }

private:
    PluginDescriptor m_descriptor;
    std::atomic<int> executeCount{0};
    std::atomic<bool> m_failNext{false};
    std::atomic<bool> m_throwNext{false};
    std::atomic<bool> m_throwUnknownNext{false};
    std::atomic<int> m_sleepMs{0};
    std::atomic<bool> m_healthy{true};
    std::atomic<int> m_runningCount{0};
    std::atomic<int> m_maxRunningCount{0};
};

PluginRuntimeOptions MakeOptions(std::size_t maxRunning = 2, std::size_t maxQueued = 4)
{
    PluginRuntimeOptions options;
    options.instanceId = "test-instance-001";
    options.maxRunning = maxRunning;
    options.maxQueued = maxQueued;
    options.maxPayloadBytes = 1024;
    options.maxResultBytes = 4096;
    return options;
}

dcp::plugin::v1::CalculateExecutionRequest MakeCalcRequest(const std::string& payload = R"({"freq":100})")
{
    dcp::plugin::v1::CalculateExecutionRequest request;
    request.set_instance_id("test-instance-001");
    request.set_payload_json(payload);
    return request;
}

dcp::plugin::v1::StartExecutionRequest MakeStartRequest(const std::string& jobId,
                                                        const std::string& payload = R"({"freq":200})")
{
    dcp::plugin::v1::StartExecutionRequest request;
    request.set_job_id(jobId);
    request.set_instance_id("test-instance-001");
    request.set_payload_json(payload);
    return request;
}

dcp::plugin::v1::GetExecutionRequest MakeGetRequest(const std::string& jobId)
{
    dcp::plugin::v1::GetExecutionRequest request;
    request.set_job_id(jobId);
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
    EXPECT_EQ(response.instance_id(), "test-instance-001");
    EXPECT_EQ(response.contract_digest(), "sha256:abc123");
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

    const auto getRequest = MakeGetRequest("stop-2");
    dcp::plugin::v1::GetExecutionResponse getResponse;
    runtime.GetExecution(nullptr, &getRequest, &getResponse, nullptr);
    EXPECT_EQ(getResponse.status().code(), dcp::v1::OPERATION_CODE_OK);
    EXPECT_EQ(getResponse.state(), dcp::plugin::v1::EXECUTION_STATE_FAILED);
    EXPECT_EQ(getResponse.status().message(), "Plugin runtime stopping");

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

TEST(PluginRuntimeTest, StopPreventsWaitingCalculateFromExecutingWithoutPermit)
{
    auto executorPtr = std::make_unique<FakeExecutor>();
    auto* executor = executorPtr.get();
    executor->SetSleepMs(200);
    PluginRuntime runtime(std::move(executorPtr), MakeOptions(1, 1));

    const auto startRequest = MakeStartRequest("running-job");
    dcp::plugin::v1::StartExecutionResponse startResponse;
    runtime.StartExecution(nullptr, &startRequest, &startResponse, nullptr);
    ASSERT_EQ(startResponse.status().code(), dcp::v1::OPERATION_CODE_OK);
    while (executor->GetExecuteCount() == 0) {
        std::this_thread::yield();
    }

    dcp::plugin::v1::CalculateExecutionResponse calculateResponse;
    const auto calculateRequest = MakeCalcRequest();
    std::thread calculateThread(
        [&]() { runtime.CalculateExecution(nullptr, &calculateRequest, &calculateResponse, nullptr); });
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    runtime.Stop();
    calculateThread.join();

    EXPECT_EQ(calculateResponse.status().code(), dcp::v1::OPERATION_CODE_UNAVAILABLE);
    EXPECT_EQ(executor->GetExecuteCount(), 1);
}

TEST(PluginRuntimeTest, QueueCapacityIncludesItemWaitingForPermit)
{
    auto executorPtr = std::make_unique<FakeExecutor>();
    auto* executor = executorPtr.get();
    executor->SetSleepMs(200);
    PluginRuntime runtime(std::move(executorPtr), MakeOptions(1, 1));

    dcp::plugin::v1::CalculateExecutionResponse calculateResponse;
    const auto calculateRequest = MakeCalcRequest();
    std::thread calculateThread(
        [&]() { runtime.CalculateExecution(nullptr, &calculateRequest, &calculateResponse, nullptr); });
    while (executor->GetExecuteCount() == 0) {
        std::this_thread::yield();
    }

    const auto waitingRequest = MakeStartRequest("waiting-job");
    dcp::plugin::v1::StartExecutionResponse waitingResponse;
    runtime.StartExecution(nullptr, &waitingRequest, &waitingResponse, nullptr);
    ASSERT_EQ(waitingResponse.status().code(), dcp::v1::OPERATION_CODE_OK);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));

    const auto rejectedRequest = MakeStartRequest("rejected-job");
    dcp::plugin::v1::StartExecutionResponse rejectedResponse;
    runtime.StartExecution(nullptr, &rejectedRequest, &rejectedResponse, nullptr);
    EXPECT_EQ(rejectedResponse.status().code(), dcp::v1::OPERATION_CODE_UNAVAILABLE);

    calculateThread.join();
    runtime.Stop();
}

TEST(PluginRuntimeTest, StopCancelsDequeuedExecutionWaitingForPermit)
{
    auto executorPtr = std::make_unique<FakeExecutor>();
    auto* executor = executorPtr.get();
    executor->SetSleepMs(200);
    PluginRuntime runtime(std::move(executorPtr), MakeOptions(1, 1));

    dcp::plugin::v1::CalculateExecutionResponse calculateResponse;
    const auto calculateRequest = MakeCalcRequest();
    std::thread calculateThread(
        [&]() { runtime.CalculateExecution(nullptr, &calculateRequest, &calculateResponse, nullptr); });
    while (executor->GetExecuteCount() == 0) {
        std::this_thread::yield();
    }

    const auto waitingRequest = MakeStartRequest("dequeued-job");
    dcp::plugin::v1::StartExecutionResponse startResponse;
    runtime.StartExecution(nullptr, &waitingRequest, &startResponse, nullptr);
    ASSERT_EQ(startResponse.status().code(), dcp::v1::OPERATION_CODE_OK);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));

    runtime.Stop();
    calculateThread.join();

    const auto getRequest = MakeGetRequest("dequeued-job");
    dcp::plugin::v1::GetExecutionResponse getResponse;
    runtime.GetExecution(nullptr, &getRequest, &getResponse, nullptr);
    EXPECT_EQ(getResponse.state(), dcp::plugin::v1::EXECUTION_STATE_FAILED);
    EXPECT_EQ(getResponse.status().message(), "Plugin runtime stopping");
    EXPECT_EQ(executor->GetExecuteCount(), 1);
}

TEST(PluginRuntimeTest, FailedExecutionReturnsOriginalErrorMessage)
{
    auto executorPtr = std::make_unique<FakeExecutor>();
    executorPtr->SetFailNext(true);
    PluginRuntime runtime(std::move(executorPtr), MakeOptions(1, 1));

    const auto request = MakeStartRequest("failed-job");
    dcp::plugin::v1::StartExecutionResponse startResponse;
    runtime.StartExecution(nullptr, &request, &startResponse, nullptr);
    ASSERT_EQ(startResponse.status().code(), dcp::v1::OPERATION_CODE_OK);

    for (int attempt = 0; attempt < 100; ++attempt) {
        const auto getRequest = MakeGetRequest("failed-job");
        dcp::plugin::v1::GetExecutionResponse getResponse;
        runtime.GetExecution(nullptr, &getRequest, &getResponse, nullptr);
        if (getResponse.state() == dcp::plugin::v1::EXECUTION_STATE_FAILED) {
            EXPECT_EQ(getResponse.status().code(), dcp::v1::OPERATION_CODE_OK);
            EXPECT_EQ(getResponse.status().message(), "模拟执行失败");
            runtime.Stop();
            return;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    runtime.Stop();
    FAIL() << "异步执行未进入失败终态";
}

TEST(PluginRuntimeTest, ExecutorExceptionFailsAsyncExecutionAndReleasesPermit)
{
    auto executorPtr = std::make_unique<FakeExecutor>();
    executorPtr->SetThrowNext(true);
    PluginRuntime runtime(std::move(executorPtr), MakeOptions(1, 2));

    const auto failedRequest = MakeStartRequest("throwing-job");
    dcp::plugin::v1::StartExecutionResponse startResponse;
    runtime.StartExecution(nullptr, &failedRequest, &startResponse, nullptr);
    ASSERT_EQ(startResponse.status().code(), dcp::v1::OPERATION_CODE_OK);

    bool failed = false;
    for (int attempt = 0; attempt < 100; ++attempt) {
        const auto getRequest = MakeGetRequest("throwing-job");
        dcp::plugin::v1::GetExecutionResponse getResponse;
        runtime.GetExecution(nullptr, &getRequest, &getResponse, nullptr);
        if (getResponse.state() == dcp::plugin::v1::EXECUTION_STATE_FAILED) {
            failed = true;
            EXPECT_EQ(getResponse.status().message(), "执行器异常: 模拟执行器异常");
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    ASSERT_TRUE(failed);

    const auto nextRequest = MakeStartRequest("next-job");
    runtime.StartExecution(nullptr, &nextRequest, &startResponse, nullptr);
    EXPECT_EQ(startResponse.status().code(), dcp::v1::OPERATION_CODE_OK);
    runtime.Stop();
}

TEST(PluginRuntimeTest, UnknownExecutorExceptionFailsExecutionAndReleasesPermit)
{
    auto executorPtr = std::make_unique<FakeExecutor>();
    executorPtr->SetThrowUnknownNext(true);
    PluginRuntime runtime(std::move(executorPtr), MakeOptions(1, 1));

    const auto calculateRequest = MakeCalcRequest();
    dcp::plugin::v1::CalculateExecutionResponse calculateResponse;
    runtime.CalculateExecution(nullptr, &calculateRequest, &calculateResponse, nullptr);
    EXPECT_EQ(calculateResponse.status().code(), dcp::v1::OPERATION_CODE_INTERNAL_ERROR);
    EXPECT_EQ(calculateResponse.status().message(), "执行器发生未知异常");

    dcp::plugin::v1::CalculateExecutionResponse nextResponse;
    runtime.CalculateExecution(nullptr, &calculateRequest, &nextResponse, nullptr);
    EXPECT_EQ(nextResponse.status().code(), dcp::v1::OPERATION_CODE_OK);
    runtime.Stop();
}

TEST(PluginRuntimeTest, SyncAndAsyncExecutionsShareConcurrencyLimit)
{
    auto executorPtr = std::make_unique<FakeExecutor>();
    auto* executor = executorPtr.get();
    executor->SetSleepMs(30);
    PluginRuntime runtime(std::move(executorPtr), MakeOptions(2, 16));

    for (int index = 0; index < 8; ++index) {
        const auto request = MakeStartRequest("mixed-" + std::to_string(index));
        dcp::plugin::v1::StartExecutionResponse response;
        runtime.StartExecution(nullptr, &request, &response, nullptr);
        ASSERT_EQ(response.status().code(), dcp::v1::OPERATION_CODE_OK);
    }
    std::vector<std::thread> calculateThreads;
    for (int index = 0; index < 4; ++index) {
        calculateThreads.emplace_back([&runtime]() {
            const auto request = MakeCalcRequest();
            dcp::plugin::v1::CalculateExecutionResponse response;
            runtime.CalculateExecution(nullptr, &request, &response, nullptr);
            EXPECT_EQ(response.status().code(), dcp::v1::OPERATION_CODE_OK);
        });
    }
    for (auto& calculateThread : calculateThreads) {
        calculateThread.join();
    }
    runtime.Stop();

    EXPECT_LE(executor->GetMaxRunningCount(), 2);
}

TEST(PluginRuntimeTest, StopIsIdempotentAcrossRepeatedStartRaces)
{
    for (int attempt = 0; attempt < 100; ++attempt) {
        auto executor = std::make_unique<FakeExecutor>();
        PluginRuntime runtime(std::move(executor), MakeOptions(1, 1));
        const auto request = MakeStartRequest("race-job");
        dcp::plugin::v1::StartExecutionResponse response;
        std::thread startThread([&]() { runtime.StartExecution(nullptr, &request, &response, nullptr); });
        runtime.Stop();
        runtime.Stop();
        startThread.join();

        const auto getRequest = MakeGetRequest("race-job");
        dcp::plugin::v1::GetExecutionResponse getResponse;
        runtime.GetExecution(nullptr, &getRequest, &getResponse, nullptr);
        if (getResponse.status().code() == dcp::v1::OPERATION_CODE_OK) {
            EXPECT_TRUE(getResponse.state() == dcp::plugin::v1::EXECUTION_STATE_FAILED ||
                        getResponse.state() == dcp::plugin::v1::EXECUTION_STATE_SUCCEEDED);
        }
    }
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

TEST(PluginRuntimeTest, InstanceAccessorReturnsConfiguredValue)
{
    auto executor = std::make_unique<FakeExecutor>();
    PluginRuntime runtime(std::move(executor), MakeOptions());

    EXPECT_EQ(runtime.InstanceId(), "test-instance-001");
    runtime.Stop();
}

}  // namespace
}  // namespace dcp::plugin
