/**
 * @file WorkerComponentTest.cpp
 * @brief WorkerComponent 单元测试
 *
 * 验证模型 B 下插件自注册到 WorkerComponent 后的执行路由：
 * - 通过 PluginRegistrationService 注册一个 fake 插件（含 Handshake 验证）
 * - WorkerComponent 按 route_key 路由到 fake 插件执行
 */

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <mutex>
#include <thread>
#include <unordered_map>

#include <brpc/controller.h>
#include <brpc/server.h>
#include <gtest/gtest.h>
#include <google/protobuf/stubs/callback.h>

#include "Plugin/Registration/PluginRegistrationService.h"
#include "Identity/Uuid.h"
#include "WorkerComponent.h"
#include "operation_status.pb.h"
#include "plugin_registration.pb.h"
#include "plugin_runtime.pb.h"
#include "plugins/PluginConstants.h"

namespace dcp {
namespace {

template <typename TPredicate>
bool WaitUntil(TPredicate predicate, std::chrono::milliseconds timeout)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        if (predicate()) {
            return true;
        }
        std::this_thread::yield();
    }
    return predicate();
}

// 模拟插件进程提供的 PluginRuntimeService
class FakePluginRuntimeService : public dcp::plugin::v1::PluginRuntimeService
{
public:
    void Handshake(google::protobuf::RpcController* /*cntl*/, const dcp::plugin::v1::PluginHandshakeRequest* request,
                   dcp::plugin::v1::PluginHandshakeResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard guard(done);
        // 回填请求的协议版本，通过 PluginRegistrationService::VerifyPlugin 的版本一致性校验
        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_OK);
        response->mutable_status()->set_message("握手成功");
        response->set_protocol_version(request->protocol_version());
        response->set_route_key(handshakeRouteKey.empty() ? request->expected_route_key() : handshakeRouteKey);
        response->set_plugin_version(handshakePluginVersion.empty() ? request->expected_plugin_version()
                                                                    : handshakePluginVersion);
        response->set_instance_id(handshakeInstanceId.empty() ? request->expected_instance_id() : handshakeInstanceId);
        response->set_metadata_digest(handshakeMetadataDigest.empty() ? request->expected_metadata_digest()
                                                                      : handshakeMetadataDigest);
    }

    void CalculateExecution(google::protobuf::RpcController* cntl,
                            const dcp::plugin::v1::CalculateExecutionRequest* request,
                            dcp::plugin::v1::CalculateExecutionResponse* response,
                            google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard guard(done);
        lastRequest.CopyFrom(*request);
        if (onExecute) {
            onExecute();
        }
        if (failExecute) {
            cntl->SetFailed("旧插件实例执行失败");
            return;
        }

        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_OK);
        response->mutable_status()->set_message("executed");
        (*response->mutable_result()->mutable_fields())["value"].set_string_value("fake-result");
    }

    void HealthCheck(google::protobuf::RpcController* /*cntl*/,
                     const dcp::plugin::v1::PluginHealthCheckRequest* /*request*/,
                     dcp::plugin::v1::PluginHealthCheckResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard guard(done);
        if (onHealthCheck) {
            onHealthCheck();
        }
        response->mutable_status()->set_code(healthCode);
    }

    void StartExecution(google::protobuf::RpcController* /*controller*/,
                        const dcp::plugin::v1::StartExecutionRequest* request,
                        dcp::plugin::v1::StartExecutionResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard guard(done);
        lastStartRequest.CopyFrom(*request);
        startExecutionCount.fetch_add(1);
        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_OK);
        response->mutable_status()->set_message("ok");
    }

    void GetExecution(google::protobuf::RpcController* /*controller*/,
                      const dcp::plugin::v1::GetExecutionRequest* request,
                      dcp::plugin::v1::GetExecutionResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard guard(done);
        lastGetRequest.CopyFrom(*request);
        getExecutionCount.fetch_add(1);
        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_OK);
        response->set_job_id(request->job_id());
        response->set_state(dcp::plugin::v1::EXECUTION_STATE_SUCCEEDED);
        response->set_progress_percent(100);
        (*response->mutable_result()->mutable_fields())["value"].set_string_value("async-result");
    }

    dcp::plugin::v1::CalculateExecutionRequest lastRequest;
    std::function<void()> onExecute;
    std::function<void()> onHealthCheck;
    bool failExecute = false;
    dcp::v1::OperationCode healthCode = dcp::v1::OPERATION_CODE_OK;
    std::string handshakeRouteKey;
    std::string handshakePluginVersion;
    std::string handshakeInstanceId;
    std::string handshakeMetadataDigest;
    dcp::plugin::v1::StartExecutionRequest lastStartRequest;
    dcp::plugin::v1::GetExecutionRequest lastGetRequest;
    std::atomic<int> startExecutionCount{0};
    std::atomic<int> getExecutionCount{0};
};

class WorkerComponentTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_pluginService = std::make_unique<FakePluginRuntimeService>();
        m_pluginServer = std::make_unique<brpc::Server>();
        ASSERT_EQ(0, m_pluginServer->AddService(m_pluginService.get(), brpc::SERVER_DOESNT_OWN_SERVICE));
        brpc::ServerOptions opts;
        opts.idle_timeout_sec = -1;
        ASSERT_EQ(0, m_pluginServer->Start("127.0.0.1:0", &opts));
        m_pluginPort = m_pluginServer->listen_address().port;

        m_workerComponent = std::make_unique<WorkerComponent>();
    }

    void TearDown() override
    {
        m_workerComponent.reset();
        m_pluginServer->Stop(0);
        m_pluginServer->Join();
        m_pluginServer.reset();
        m_pluginService.reset();
    }

    bool RegisterPluginAt(const std::string& declaredRouteKey, const std::string& instanceId, int port,
                          std::int64_t pluginId, const std::vector<std::string>& functions,
                          dcp::worker::v1::RegisterPluginResponse* registrationResponse = nullptr,
                          bool includePluginDescriptor = true)
    {
        const std::string resolvedInstanceId = ResolveInstanceId(instanceId);
        const bool isHost = declaredRouteKey.rfind("host/", 0) == 0;
        const std::string routeKey = isHost ? declaredRouteKey : "model/" + std::to_string(pluginId);
        m_pluginService->handshakeRouteKey = routeKey;
        m_pluginService->handshakePluginVersion = "1.0";
        m_pluginService->handshakeInstanceId = resolvedInstanceId;
        m_pluginService->handshakeMetadataDigest = "digest-" + routeKey;
        dcp::worker::v1::RegisterPluginRequest req;
        req.set_route_key(routeKey);
        req.set_instance_id(resolvedInstanceId);
        req.set_rpc_endpoint("127.0.0.1:" + std::to_string(port));
        req.set_protocol_version(kPluginProtocolVersion);
        req.set_plugin_version("1.0");
        req.set_metadata_digest("digest-" + routeKey);
        if (includePluginDescriptor) {
            auto* descriptor = req.mutable_plugin_descriptor();
            descriptor->set_plugin_id(pluginId);
            if (isHost) {
                descriptor->set_type(dcp::v1::PLUGIN_TYPE_HOST);
                for (const auto& function : functions) {
                    descriptor->mutable_host()->add_capabilities(function);
                }
            } else {
                descriptor->set_type(dcp::v1::PLUGIN_TYPE_MODEL);
                if (!functions.empty()) {
                    descriptor->mutable_model()->set_algorithm(functions.front());
                }
                req.set_model_info_json("{}");
            }
        }

        dcp::worker::v1::RegisterPluginResponse resp;
        google::protobuf::Closure* done = google::protobuf::NewCallback([]() {});
        m_workerComponent->GetRegistrationService()->RegisterPlugin(nullptr, &req, &resp, done);
        if (registrationResponse != nullptr) {
            registrationResponse->CopyFrom(resp);
        }
        return resp.status().code() == dcp::v1::OPERATION_CODE_OK;
    }

    bool RegisterPlugin(const std::string& declaredRouteKey, std::int64_t pluginId,
                        const std::vector<std::string>& functions)
    {
        return RegisterPluginAt(declaredRouteKey, "test-instance-" + declaredRouteKey, m_pluginPort, pluginId,
                                functions);
    }

    std::string ResolveInstanceId(const std::string& instanceLabel)
    {
        const auto existing = m_instanceIds.find(instanceLabel);
        if (existing != m_instanceIds.end()) {
            return existing->second;
        }
        const std::string instanceId = GenerateUuidV4();
        m_instanceIds.emplace(instanceLabel, instanceId);
        return instanceId;
    }

    std::unique_ptr<FakePluginRuntimeService> m_pluginService;
    std::unique_ptr<brpc::Server> m_pluginServer;
    int m_pluginPort = 0;
    std::unique_ptr<WorkerComponent> m_workerComponent;
    std::unordered_map<std::string, std::string> m_instanceIds;
};

TEST(WorkerComponentLifecycleTest, StopHealthProbeWakesPeriodicWaitPromptly)
{
    WorkerComponent workerComponent;
    workerComponent.StartHealthProbe();
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    const auto stopStartedAt = std::chrono::steady_clock::now();
    workerComponent.StopHealthProbe();
    const auto stopLatency =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - stopStartedAt);

    EXPECT_LT(stopLatency.count(), 500);
}

TEST_F(WorkerComponentTest, CalculateByRouteUsesRegisteredInstanceId)
{
    ASSERT_TRUE(RegisterPlugin("host/1001", /*id*/ 1001, {"my-func"}));

    dcp::v1::CalculateTaskRequest request;
    request.set_route_key("host/1001");
    request.set_payload_json(R"({"key":"value"})");
    dcp::v1::CalculateTaskResponse response;

    m_workerComponent->CalculateTask(request, &response);

    ASSERT_EQ(dcp::v1::OPERATION_CODE_OK, response.status().code());
    EXPECT_EQ(response.result().fields().at("value").string_value(), "fake-result");
    EXPECT_EQ(m_pluginService->lastRequest.route_key(), "host/1001");
    EXPECT_EQ(m_pluginService->lastRequest.instance_id(), ResolveInstanceId("test-instance-host/1001"));
}

TEST_F(WorkerComponentTest, SyncAndAsyncExecutionsShareOneCapacityLimit)
{
    m_workerComponent = std::make_unique<WorkerComponent>(1);
    ASSERT_TRUE(RegisterPlugin("host/1001", 1001, {"calculate"}));
    std::mutex executionMutex;
    std::condition_variable executionCondition;
    bool calculateEntered = false;
    bool allowCalculateToReturn = false;
    m_pluginService->onExecute = [&]() {
        std::unique_lock<std::mutex> lock(executionMutex);
        calculateEntered = true;
        executionCondition.notify_all();
        executionCondition.wait(lock, [&]() { return allowCalculateToReturn; });
    };

    dcp::v1::CalculateTaskRequest calculateRequest;
    calculateRequest.set_route_key("host/1001");
    calculateRequest.set_payload_json("{}");
    dcp::v1::CalculateTaskResponse calculateResponse;
    std::thread calculateThread([&]() { m_workerComponent->CalculateTask(calculateRequest, &calculateResponse); });
    {
        std::unique_lock<std::mutex> lock(executionMutex);
        executionCondition.wait(lock, [&]() { return calculateEntered; });
    }

    dcp::v1::StartTaskRequest startRequest;
    startRequest.set_job_id("job-blocked-by-sync-capacity");
    startRequest.set_route_key("host/1001");
    startRequest.set_payload_json("{}");
    dcp::v1::StartTaskResponse startResponse;
    const WorkerExecutionFailureReason failureReason = m_workerComponent->StartTask(startRequest, &startResponse);

    EXPECT_EQ(WorkerExecutionFailureReason::kCapacityExhausted, failureReason);
    EXPECT_EQ(dcp::v1::OPERATION_CODE_UNAVAILABLE, startResponse.status().code());
    EXPECT_EQ(1U, m_workerComponent->ActiveTaskCount());
    {
        std::lock_guard<std::mutex> lock(executionMutex);
        allowCalculateToReturn = true;
    }
    executionCondition.notify_all();
    calculateThread.join();
    EXPECT_EQ(dcp::v1::OPERATION_CODE_OK, calculateResponse.status().code());
    EXPECT_EQ(0U, m_workerComponent->ActiveTaskCount());
}

TEST_F(WorkerComponentTest, RejectsPluginWithoutDescriptor)
{
    constexpr const char* kPluginId = "route-only-plugin";
    ASSERT_FALSE(RegisterPluginAt(kPluginId, "route-only-instance", m_pluginPort, 1001, {}, nullptr, false));
    EXPECT_TRUE(m_workerComponent->ListSupportedRouteKeys().empty());
    EXPECT_TRUE(m_workerComponent->ListLivePluginInfos().empty());
}

TEST_F(WorkerComponentTest, RejectsHandshakeRouteKeyOrInstanceIdMismatch)
{
    m_pluginService->handshakeRouteKey = "伪造插件";

    dcp::worker::v1::RegisterPluginRequest request;
    request.set_route_key("expected-plugin");
    request.set_instance_id(ResolveInstanceId("expected-instance"));
    request.set_rpc_endpoint("127.0.0.1:" + std::to_string(m_pluginPort));
    request.set_protocol_version(kPluginProtocolVersion);
    request.set_plugin_version("1.0");
    request.set_metadata_digest("expected-digest");
    auto* descriptor = request.mutable_plugin_descriptor();
    descriptor->set_plugin_id(-1);
    descriptor->set_type(dcp::v1::PLUGIN_TYPE_HOST);
    descriptor->mutable_host()->add_capabilities("calculate");
    dcp::worker::v1::RegisterPluginResponse response;
    m_workerComponent->GetRegistrationService()->RegisterPlugin(nullptr, &request, &response, nullptr);

    EXPECT_NE(response.status().code(), dcp::v1::OPERATION_CODE_OK);
    EXPECT_FALSE(m_workerComponent->HasPlugin("expected-plugin"));
}

TEST_F(WorkerComponentTest, RejectsDisallowedEndpointBeforeHandshake)
{
    m_pluginService->handshakeRouteKey = "endpoint-plugin";
    m_pluginService->handshakeInstanceId = ResolveInstanceId("endpoint-instance");
    m_pluginService->handshakeMetadataDigest = "endpoint-digest";

    dcp::worker::v1::RegisterPluginRequest request;
    request.set_route_key("endpoint-plugin");
    request.set_instance_id(ResolveInstanceId("endpoint-instance"));
    request.set_rpc_endpoint("169.254.169.254:80");
    request.set_protocol_version(kPluginProtocolVersion);
    request.set_plugin_version("1.0");
    request.set_metadata_digest("endpoint-digest");
    auto* descriptor = request.mutable_plugin_descriptor();
    descriptor->set_plugin_id(-1);
    descriptor->set_type(dcp::v1::PLUGIN_TYPE_HOST);
    descriptor->mutable_host()->add_capabilities("calculate");
    dcp::worker::v1::RegisterPluginResponse response;
    m_workerComponent->GetRegistrationService()->RegisterPlugin(nullptr, &request, &response, nullptr);

    EXPECT_NE(response.status().code(), dcp::v1::OPERATION_CODE_OK);
    EXPECT_FALSE(m_workerComponent->HasPlugin("endpoint-plugin"));
}

TEST_F(WorkerComponentTest, RejectsWildcardAdvertiseEndpointEvenWhenAllowlisted)
{
    m_workerComponent->GetRegistrationService()->SetAllowedEndpointHosts({"0.0.0.0"});
    dcp::worker::v1::RegisterPluginRequest request;
    request.set_route_key("host/1001");
    request.set_instance_id(ResolveInstanceId("wildcard-instance"));
    request.set_rpc_endpoint("0.0.0.0:9001");
    request.set_protocol_version(kPluginProtocolVersion);
    request.set_plugin_version("1.0");
    request.set_metadata_digest("wildcard-digest");
    auto* descriptor = request.mutable_plugin_descriptor();
    descriptor->set_plugin_id(1001);
    descriptor->set_type(dcp::v1::PLUGIN_TYPE_HOST);
    descriptor->mutable_host()->add_capabilities("calculate");
    dcp::worker::v1::RegisterPluginResponse response;

    m_workerComponent->GetRegistrationService()->RegisterPlugin(nullptr, &request, &response, nullptr);

    EXPECT_EQ(dcp::v1::OPERATION_CODE_INVALID_ARGUMENT, response.status().code());
    EXPECT_FALSE(m_workerComponent->HasPlugin("host/1001"));
}

TEST_F(WorkerComponentTest, RejectsUnsupportedProtocolVersionBeforeHandshake)
{
    dcp::worker::v1::RegisterPluginRequest request;
    request.set_route_key("versioned-plugin");
    request.set_instance_id(ResolveInstanceId("versioned-instance"));
    request.set_rpc_endpoint("127.0.0.1:" + std::to_string(m_pluginPort));
    request.set_protocol_version(kPluginProtocolVersion - 1);
    request.set_plugin_version("1.0");
    request.set_metadata_digest("versioned-digest");
    dcp::worker::v1::RegisterPluginResponse response;

    m_workerComponent->GetRegistrationService()->RegisterPlugin(nullptr, &request, &response, nullptr);

    EXPECT_EQ(dcp::v1::OPERATION_CODE_INVALID_ARGUMENT, response.status().code());
    EXPECT_FALSE(m_workerComponent->HasPlugin("versioned-plugin"));
}

TEST_F(WorkerComponentTest, RejectsOversizedRegistrationFieldBeforeHandshake)
{
    dcp::worker::v1::RegisterPluginRequest request;
    request.set_route_key(std::string(kMaxRouteKeyBytes + 1, 'a'));
    request.set_instance_id(ResolveInstanceId("bounded-instance"));
    request.set_rpc_endpoint("127.0.0.1:" + std::to_string(m_pluginPort));
    request.set_protocol_version(kPluginProtocolVersion);
    request.set_plugin_version("1.0");
    request.set_metadata_digest("bounded-digest");
    dcp::worker::v1::RegisterPluginResponse response;

    m_workerComponent->GetRegistrationService()->RegisterPlugin(nullptr, &request, &response, nullptr);

    EXPECT_EQ(dcp::v1::OPERATION_CODE_INVALID_ARGUMENT, response.status().code());
    EXPECT_EQ(0U, m_workerComponent->GetPluginCount());
}

TEST_F(WorkerComponentTest, ListAlgorithmsAfterRegister)
{
    ASSERT_TRUE(RegisterPlugin("host/1001", /*id*/ 1001, {"func-a", "func-b"}));

    auto algorithms = m_workerComponent->ListAlgorithms();
    EXPECT_EQ(algorithms.size(), 2u);
}

TEST_F(WorkerComponentTest, LivePluginSnapshotComesFromLeaseDirectory)
{
    ASSERT_TRUE(RegisterPluginAt("snapshot-plugin", "snapshot-instance", m_pluginPort, 42, {"my-func"}));

    const auto plugins = m_workerComponent->ListLivePluginInfos();
    ASSERT_EQ(1U, plugins.size());
    EXPECT_EQ("model/42", plugins[0].route_key());
    EXPECT_EQ(ResolveInstanceId("snapshot-instance"), plugins[0].instance_id());
    EXPECT_EQ("127.0.0.1:" + std::to_string(m_pluginPort), plugins[0].advertised_endpoint());
    EXPECT_EQ(42, plugins[0].plugin_descriptor().plugin_id());
    EXPECT_EQ(dcp::v1::PLUGIN_TYPE_MODEL, plugins[0].plugin_descriptor().type());
    EXPECT_EQ("my-func", plugins[0].plugin_descriptor().model().algorithm());
}

// 层 1：同 route_key 同 port 重复注册应幂等成功，不破坏既有路由
TEST_F(WorkerComponentTest, ReRegisterSamePortIsIdempotent)
{
    dcp::worker::v1::RegisterPluginResponse firstRegistration;
    dcp::worker::v1::RegisterPluginResponse secondRegistration;
    ASSERT_TRUE(RegisterPluginAt("host/1001", "same-instance", m_pluginPort, 1001, {"my-func"}, &firstRegistration));
    EXPECT_TRUE(RegisterPluginAt("host/1001", "same-instance", m_pluginPort, 1001, {"my-func"}, &secondRegistration));
    EXPECT_EQ(1u, m_workerComponent->GetPluginCount());
    EXPECT_EQ(firstRegistration.lease_ttl_ms(), secondRegistration.lease_ttl_ms());
}

TEST_F(WorkerComponentTest, StaleHealthFailureDoesNotEvictReplacementInstance)
{
    constexpr const char* kPluginId = "host/1001";
    ASSERT_TRUE(RegisterPluginAt(kPluginId, "instance-old", m_pluginPort, 1001, {"my-func"}));

    FakePluginRuntimeService replacementService;
    brpc::Server replacementServer;
    ASSERT_EQ(replacementServer.AddService(&replacementService, brpc::SERVER_DOESNT_OWN_SERVICE), 0);
    brpc::ServerOptions options;
    options.idle_timeout_sec = -1;
    ASSERT_EQ(replacementServer.Start("127.0.0.1:0", &options), 0);
    const int replacementPort = replacementServer.listen_address().port;

    std::atomic<bool> healthCheckEntered{false};
    m_pluginService->healthCode = dcp::v1::OPERATION_CODE_UNAVAILABLE;
    m_pluginService->onHealthCheck = [&]() {
        const bool registered = RegisterPluginAt(kPluginId, "instance-new", replacementPort, 1001, {"my-func"});
        healthCheckEntered.store(registered, std::memory_order_release);
    };

    m_workerComponent->StartHealthProbe();
    for (int attempt = 0; attempt < 100 && !healthCheckEntered.load(std::memory_order_acquire); ++attempt) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    m_workerComponent->StopHealthProbe();

    ASSERT_TRUE(healthCheckEntered.load(std::memory_order_acquire));
    EXPECT_TRUE(m_workerComponent->HasPlugin(kPluginId));

    replacementServer.Stop(0);
    replacementServer.Join();
}

TEST_F(WorkerComponentTest, HealthProbeNeverExceedsConfiguredConcurrency)
{
    WorkerComponentOptions componentOptions;
    componentOptions.healthProbeIntervalMs = 60000;
    componentOptions.maxConcurrentHealthProbes = 2;
    m_workerComponent = std::make_unique<WorkerComponent>(componentOptions);
    for (int index = 0; index < 6; ++index) {
        const std::int64_t pluginId = 1001 + index;
        ASSERT_TRUE(RegisterPluginAt("host/" + std::to_string(pluginId), "health-instance-" + std::to_string(index),
                                     m_pluginPort, pluginId, {"calculate-" + std::to_string(index)}));
    }

    std::mutex healthMutex;
    std::condition_variable healthCondition;
    bool releaseHealthChecks = false;
    std::atomic<int> currentHealthChecks{0};
    std::atomic<int> maximumHealthChecks{0};
    m_pluginService->onHealthCheck = [&]() {
        const int concurrentHealthChecks = currentHealthChecks.fetch_add(1) + 1;
        int observedMaximum = maximumHealthChecks.load();
        while (observedMaximum < concurrentHealthChecks &&
               !maximumHealthChecks.compare_exchange_weak(observedMaximum, concurrentHealthChecks)) {
        }
        std::unique_lock<std::mutex> lock(healthMutex);
        healthCondition.wait(lock, [&]() { return releaseHealthChecks; });
        currentHealthChecks.fetch_sub(1);
    };

    ASSERT_TRUE(m_workerComponent->StartHealthProbe());
    ASSERT_TRUE(WaitUntil([&]() { return currentHealthChecks.load() == 2; }, std::chrono::milliseconds(200)));
    {
        std::lock_guard<std::mutex> lock(healthMutex);
        releaseHealthChecks = true;
    }
    healthCondition.notify_all();
    m_workerComponent->StopHealthProbe();

    EXPECT_EQ(2, maximumHealthChecks.load());
}

TEST_F(WorkerComponentTest, StaleUnregisterDoesNotRemoveReplacementInstance)
{
    constexpr const char* kPluginId = "host/1001";
    ASSERT_TRUE(RegisterPluginAt(kPluginId, "instance-old", m_pluginPort, 1001, {"my-func"}));

    FakePluginRuntimeService replacementService;
    brpc::Server replacementServer;
    ASSERT_EQ(replacementServer.AddService(&replacementService, brpc::SERVER_DOESNT_OWN_SERVICE), 0);
    brpc::ServerOptions options;
    options.idle_timeout_sec = -1;
    ASSERT_EQ(replacementServer.Start("127.0.0.1:0", &options), 0);
    const int replacementPort = replacementServer.listen_address().port;
    ASSERT_TRUE(RegisterPluginAt(kPluginId, "instance-new", replacementPort, 1001, {"my-func"}));

    dcp::worker::v1::UnregisterPluginRequest unregisterRequest;
    unregisterRequest.set_route_key(kPluginId);
    unregisterRequest.set_instance_id(ResolveInstanceId("instance-old"));
    dcp::worker::v1::UnregisterPluginResponse unregisterResponse;
    m_workerComponent->GetRegistrationService()->UnregisterPlugin(nullptr, &unregisterRequest, &unregisterResponse,
                                                                  nullptr);

    EXPECT_EQ(unregisterResponse.status().code(), dcp::v1::OPERATION_CODE_OK);
    EXPECT_TRUE(m_workerComponent->HasPlugin(kPluginId));
    EXPECT_EQ(1U, m_workerComponent->GetPluginCount());

    replacementServer.Stop(0);
    replacementServer.Join();
}

TEST_F(WorkerComponentTest, UnregisterImmediatelyFailsTaskBoundToInstance)
{
    constexpr const char* kPluginId = "host/1001";
    constexpr const char* kInstanceLabel = "unregister-task-instance";
    ASSERT_TRUE(RegisterPluginAt(kPluginId, kInstanceLabel, m_pluginPort, 1001, {"calculate"}));

    dcp::v1::StartTaskRequest startRequest;
    startRequest.set_job_id("job-unregister-bound-instance");
    startRequest.set_route_key(kPluginId);
    startRequest.set_payload_json("{}");
    dcp::v1::StartTaskResponse startResponse;
    m_workerComponent->StartTask(startRequest, &startResponse);
    ASSERT_EQ(dcp::v1::OPERATION_CODE_OK, startResponse.status().code());

    dcp::worker::v1::UnregisterPluginRequest unregisterRequest;
    unregisterRequest.set_route_key(kPluginId);
    unregisterRequest.set_instance_id(ResolveInstanceId(kInstanceLabel));
    dcp::worker::v1::UnregisterPluginResponse unregisterResponse;
    m_workerComponent->GetRegistrationService()->UnregisterPlugin(nullptr, &unregisterRequest, &unregisterResponse,
                                                                  nullptr);
    ASSERT_EQ(dcp::v1::OPERATION_CODE_OK, unregisterResponse.status().code());

    dcp::v1::GetTaskRequest getRequest;
    getRequest.set_job_id(startRequest.job_id());
    dcp::v1::GetTaskResponse getResponse;
    m_workerComponent->GetTask(getRequest, &getResponse);

    EXPECT_EQ(dcp::v1::JOB_STATE_FAILED, getResponse.state());
    EXPECT_EQ("Plugin 实例已注销", getResponse.error_message());
    EXPECT_FALSE(m_workerComponent->HasPlugin(kPluginId));
}

TEST_F(WorkerComponentTest, RenewRequiresMatchingPluginAndInstance)
{
    constexpr const char* kPluginId = "host/1001";
    ASSERT_TRUE(RegisterPluginAt(kPluginId, "renewable-instance", m_pluginPort, 1001, {"my-func"}));

    dcp::worker::v1::RenewLeaseRequest renewRequest;
    renewRequest.set_route_key(kPluginId);
    renewRequest.set_instance_id(ResolveInstanceId("renewable-instance"));
    dcp::worker::v1::RenewLeaseResponse renewResponse;
    m_workerComponent->GetRegistrationService()->RenewLease(nullptr, &renewRequest, &renewResponse, nullptr);
    EXPECT_EQ(renewResponse.status().code(), dcp::v1::OPERATION_CODE_OK);
    EXPECT_GT(renewResponse.lease_ttl_ms(), 0);

    renewRequest.set_instance_id(GenerateUuidV4());
    dcp::worker::v1::RenewLeaseResponse staleResponse;
    m_workerComponent->GetRegistrationService()->RenewLease(nullptr, &renewRequest, &staleResponse, nullptr);
    EXPECT_EQ(staleResponse.status().code(), dcp::v1::OPERATION_CODE_NOT_FOUND);
    EXPECT_TRUE(m_workerComponent->HasPlugin(kPluginId));
}

TEST_F(WorkerComponentTest, AsyncTaskRemainsBoundToSelectedInstance)
{
    constexpr const char* kPluginId = "host/1001";
    ASSERT_TRUE(RegisterPluginAt(kPluginId, "instance-a", m_pluginPort, 1001, {"calculate"}));

    FakePluginRuntimeService secondService;
    brpc::Server secondServer;
    ASSERT_EQ(0, secondServer.AddService(&secondService, brpc::SERVER_DOESNT_OWN_SERVICE));
    brpc::ServerOptions options;
    options.idle_timeout_sec = -1;
    ASSERT_EQ(0, secondServer.Start("127.0.0.1:0", &options));
    ASSERT_TRUE(RegisterPluginAt(kPluginId, "instance-b", secondServer.listen_address().port, 1001, {"calculate"}));

    m_workerComponent->StartTaskMonitor();
    dcp::v1::StartTaskRequest request;
    request.set_job_id("job-fixed-instance");
    request.set_route_key(kPluginId);
    request.set_payload_json("{}");
    dcp::v1::StartTaskResponse response;
    m_workerComponent->StartTask(request, &response);
    ASSERT_EQ(dcp::v1::OPERATION_CODE_OK, response.status().code());

    dcp::v1::GetTaskRequest getRequest;
    getRequest.set_job_id(request.job_id());
    dcp::v1::GetTaskResponse getResponse;
    for (int attempt = 0; attempt < 100; ++attempt) {
        m_workerComponent->GetTask(getRequest, &getResponse);
        if (getResponse.state() == dcp::v1::JOB_STATE_SUCCEEDED) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    m_workerComponent->StopTaskMonitor();

    ASSERT_EQ(dcp::v1::JOB_STATE_SUCCEEDED, getResponse.state());
    EXPECT_EQ(1, m_pluginService->startExecutionCount.load() + secondService.startExecutionCount.load());
    if (m_pluginService->startExecutionCount.load() == 1) {
        EXPECT_GT(m_pluginService->getExecutionCount.load(), 0);
        EXPECT_EQ(0, secondService.getExecutionCount.load());
        EXPECT_EQ(ResolveInstanceId("instance-a"), m_pluginService->lastGetRequest.instance_id());
    } else {
        EXPECT_GT(secondService.getExecutionCount.load(), 0);
        EXPECT_EQ(0, m_pluginService->getExecutionCount.load());
        EXPECT_EQ(ResolveInstanceId("instance-b"), secondService.lastGetRequest.instance_id());
    }

    secondServer.Stop(0);
    secondServer.Join();
}

// ========== SQLite 持久化测试 ==========

TEST_F(WorkerComponentTest, PluginsInfoFromSqlite)
{
    // 初始化 SQLite 并绑定 persist 回调（模拟 WorkerApp / StandaloneApp 行为）
    ASSERT_TRUE(m_workerComponent->InitDatabase());
    m_workerComponent->GetRegistrationService()->SetPersistCallback(
        [this](const PluginRoute& route) { m_workerComponent->SavePlugin(route); });

    ASSERT_TRUE(RegisterPlugin("host/42", /*id*/ 42, {"func-a", "func-b"}));

    auto plugins = m_workerComponent->GetPluginsInfo();
    ASSERT_EQ(1u, plugins.size());
    EXPECT_EQ("host/42", plugins[0].route_key());
    EXPECT_EQ(42, plugins[0].plugin_descriptor().plugin_id());
    EXPECT_TRUE(plugins[0].model_info_json().empty());
    ASSERT_EQ(2, plugins[0].plugin_descriptor().host().capabilities_size());
    EXPECT_EQ("func-a", plugins[0].plugin_descriptor().host().capabilities(0));
    EXPECT_EQ("func-b", plugins[0].plugin_descriptor().host().capabilities(1));

    // 清理测试产生的 SQLite 文件
    m_workerComponent.reset();
    std::remove("data/plugin_runtime.db");
}

TEST_F(WorkerComponentTest, MetadataDeleteDoesNotRemoveLiveRoute)
{
    ASSERT_TRUE(m_workerComponent->InitDatabase());
    m_workerComponent->GetRegistrationService()->SetPersistCallback(
        [this](const PluginRoute& route) { m_workerComponent->SavePlugin(route); });

    ASSERT_TRUE(RegisterPlugin("host/1001", /*id*/ 1001, {"my-func"}));
    ASSERT_EQ(1u, m_workerComponent->GetPluginsInfo().size());

    // 直接从 SQLite 删除（UnregisterPlugin / EvictPlugin 路径）
    m_workerComponent->DeletePlugin(ResolveInstanceId("test-instance-host/1001"));
    EXPECT_EQ(1u, m_workerComponent->GetPluginsInfo().size());
    EXPECT_TRUE(m_workerComponent->HasPlugin("host/1001"));

    m_workerComponent.reset();
    std::remove("data/plugin_runtime.db");
}

TEST_F(WorkerComponentTest, StaleDatabaseRowIsNotReportedAsLivePlugin)
{
    const auto databasePath = (std::filesystem::temp_directory_path() / "dcp_stale_plugin_metadata.db").string();
    std::filesystem::remove(databasePath);
    ASSERT_TRUE(m_workerComponent->InitDatabase(databasePath));
    PluginRoute staleRoute;
    staleRoute.instanceId = "stale-instance";
    staleRoute.routeKey = "model/77";
    staleRoute.pluginId = 77;
    staleRoute.advertisedEndpoint = "127.0.0.1:9001";
    staleRoute.pluginVersion = "1.0";
    staleRoute.metadataDigest = "stale-digest";
    staleRoute.modelInfo = "{}";
    staleRoute.functions = {"calculate"};
    staleRoute.pluginType = "model";
    m_workerComponent->SavePlugin(staleRoute);

    EXPECT_TRUE(m_workerComponent->GetPluginsInfo().empty());
    EXPECT_FALSE(m_workerComponent->HasPlugin("stale-plugin"));
    m_workerComponent.reset();
    std::filesystem::remove(databasePath);
}

}  // namespace
}  // namespace dcp
