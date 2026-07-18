/**
 * @file WorkerComponentTest.cpp
 * @brief WorkerComponent 单元测试
 *
 * 验证模型 B 下插件自注册到 WorkerComponent 后的执行路由：
 * - 通过 PluginRegService 注册一个 fake 插件（含 Handshake 验证）
 * - WorkerComponent 按 plugin_id / catalog id 路由到 fake 插件执行
 */

#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <thread>
#include <unordered_map>

#include <brpc/controller.h>
#include <brpc/server.h>
#include <gtest/gtest.h>
#include <google/protobuf/stubs/callback.h>

#include "PluginManager/PluginRegService.h"
#include "Base/Uuid.h"
#include "WorkerComponent.h"
#include "operation_status.pb.h"
#include "plugin_registration.pb.h"
#include "plugin_runtime.pb.h"
#include "plugins/PluginConstants.h"

namespace dcp {
namespace {

// 模拟插件进程提供的 PluginRuntimeService
class FakePluginRuntimeService : public dcp::plugin::v1::PluginRuntimeService
{
public:
    void Handshake(google::protobuf::RpcController* /*cntl*/, const dcp::plugin::v1::PluginHandshakeRequest* request,
                   dcp::plugin::v1::PluginHandshakeResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard guard(done);
        // 回填请求的协议版本，通过 PluginRegService::VerifyPlugin 的版本一致性校验
        response->set_code(0);
        response->set_message("ok");
        response->set_protocol_version(request->protocol_version());
        response->set_plugin_id(handshakePluginId.empty() ? request->expected_plugin_id() : handshakePluginId);
        response->set_plugin_version(handshakePluginVersion.empty() ? request->expected_plugin_version()
                                                                    : handshakePluginVersion);
        response->set_instance_id(handshakeInstanceId.empty() ? request->expected_instance_id() : handshakeInstanceId);
        response->set_metadata_digest(handshakeMetadataDigest.empty() ? request->expected_metadata_digest()
                                                                      : handshakeMetadataDigest);
        if (handshakeAlgorithms.empty()) {
            response->mutable_algorithms()->CopyFrom(request->expected_algorithms());
        } else {
            for (const auto& algorithm : handshakeAlgorithms) {
                response->add_algorithms(algorithm);
            }
        }
    }

    void Execute(google::protobuf::RpcController* cntl, const dcp::plugin::v1::PluginExecuteRequest* request,
                 dcp::plugin::v1::PluginExecuteResponse* response, google::protobuf::Closure* done) override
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

        response->set_code(0);
        response->set_message("executed");
        (*response->mutable_result()->mutable_result()->mutable_fields())["value"].set_string_value("fake-result");
    }

    void HealthCheck(google::protobuf::RpcController* /*cntl*/,
                     const dcp::plugin::v1::PluginHealthCheckRequest* /*request*/,
                     dcp::plugin::v1::PluginHealthCheckResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard guard(done);
        if (onHealthCheck) {
            onHealthCheck();
        }
        response->set_code(healthCode);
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

    dcp::plugin::v1::PluginExecuteRequest lastRequest;
    std::function<void()> onExecute;
    std::function<void()> onHealthCheck;
    bool failExecute = false;
    int healthCode = 0;
    std::string handshakePluginId;
    std::string handshakePluginVersion;
    std::string handshakeInstanceId;
    std::string handshakeMetadataDigest;
    std::vector<std::string> handshakeAlgorithms;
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

    bool RegisterPluginAt(const std::string& pluginId, const std::string& instanceId, int port, int id,
                          const std::vector<std::string>& functions,
                          dcp::worker::v1::RegisterPluginResponse* registrationResponse = nullptr)
    {
        const std::string resolvedInstanceId = ResolveInstanceId(instanceId);
        m_pluginService->handshakePluginId = pluginId;
        m_pluginService->handshakePluginVersion = "1.0";
        m_pluginService->handshakeInstanceId = resolvedInstanceId;
        m_pluginService->handshakeMetadataDigest = "digest-" + pluginId;
        m_pluginService->handshakeAlgorithms = functions;
        dcp::worker::v1::RegisterPluginRequest req;
        req.set_route_key(id >= 0 ? "model/" + std::to_string(id) : pluginId);
        req.set_plugin_id(pluginId);
        req.set_instance_id(resolvedInstanceId);
        req.set_rpc_endpoint("127.0.0.1:" + std::to_string(port));
        req.set_protocol_version(kPluginProtocolVersion);
        req.set_plugin_version("1.0");
        req.set_metadata_digest("digest-" + pluginId);
        auto* compatibilityMetadata = req.mutable_compatibility_metadata();
        compatibilityMetadata->set_catalog_id(id);
        if (id >= 0) {
            compatibilityMetadata->set_plugin_type("model");
            compatibilityMetadata->set_model_info("{}");
        } else {
            compatibilityMetadata->set_plugin_type("host");
        }
        for (const auto& function : functions) {
            compatibilityMetadata->add_algorithms(function);
        }

        dcp::worker::v1::RegisterPluginResponse resp;
        google::protobuf::Closure* done = google::protobuf::NewCallback([]() {});
        m_workerComponent->GetRegService()->RegisterPlugin(nullptr, &req, &resp, done);
        if (registrationResponse != nullptr) {
            registrationResponse->CopyFrom(resp);
        }
        return resp.status().code() == dcp::v1::OPERATION_CODE_OK;
    }

    bool RegisterPlugin(const std::string& pluginId, int id, const std::vector<std::string>& functions)
    {
        return RegisterPluginAt(pluginId, "test-instance-" + pluginId, m_pluginPort, id, functions);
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

TEST_F(WorkerComponentTest, RegisterAndExecuteByPluginId)
{
    ASSERT_TRUE(RegisterPlugin("abc123def456", /*id*/ -1, {"my-func"}));

    dcp::plugin::v1::PluginExecuteRequest req;
    req.set_plugin_id("abc123def456");
    req.set_algorithm("my-func");
    req.set_payload_json(R"({"key":"value"})");
    req.set_request_id("job-1");

    dcp::plugin::v1::PluginExecuteResponse resp;
    ASSERT_TRUE(m_workerComponent->Execute(&req, &resp));
    EXPECT_EQ(resp.code(), 0);
    EXPECT_EQ(resp.result().result().fields().at("value").string_value(), "fake-result");
    EXPECT_EQ(m_pluginService->lastRequest.plugin_id(), "abc123def456");
    EXPECT_EQ(m_pluginService->lastRequest.algorithm(), "my-func");
    EXPECT_EQ(m_pluginService->lastRequest.request_id(), "job-1");
}

TEST_F(WorkerComponentTest, RejectsHandshakeIdentityMismatch)
{
    m_pluginService->handshakePluginId = "伪造插件";

    dcp::worker::v1::RegisterPluginRequest request;
    request.set_route_key("expected-plugin");
    request.set_plugin_id("expected-plugin");
    request.set_instance_id(ResolveInstanceId("expected-instance"));
    request.set_rpc_endpoint("127.0.0.1:" + std::to_string(m_pluginPort));
    request.set_protocol_version(kPluginProtocolVersion);
    request.set_plugin_version("1.0");
    request.set_metadata_digest("expected-digest");
    request.mutable_compatibility_metadata()->set_catalog_id(-1);
    request.mutable_compatibility_metadata()->add_algorithms("calculate");
    dcp::worker::v1::RegisterPluginResponse response;
    m_workerComponent->GetRegService()->RegisterPlugin(nullptr, &request, &response, nullptr);

    EXPECT_NE(response.status().code(), dcp::v1::OPERATION_CODE_OK);
    EXPECT_FALSE(m_workerComponent->HasPlugin("expected-plugin"));
}

TEST_F(WorkerComponentTest, RejectsDisallowedEndpointBeforeHandshake)
{
    m_pluginService->handshakePluginId = "endpoint-plugin";
    m_pluginService->handshakeInstanceId = ResolveInstanceId("endpoint-instance");
    m_pluginService->handshakeMetadataDigest = "endpoint-digest";

    dcp::worker::v1::RegisterPluginRequest request;
    request.set_route_key("endpoint-plugin");
    request.set_plugin_id("endpoint-plugin");
    request.set_instance_id(ResolveInstanceId("endpoint-instance"));
    request.set_rpc_endpoint("169.254.169.254:80");
    request.set_protocol_version(kPluginProtocolVersion);
    request.set_plugin_version("1.0");
    request.set_metadata_digest("endpoint-digest");
    request.mutable_compatibility_metadata()->set_catalog_id(-1);
    dcp::worker::v1::RegisterPluginResponse response;
    m_workerComponent->GetRegService()->RegisterPlugin(nullptr, &request, &response, nullptr);

    EXPECT_NE(response.status().code(), dcp::v1::OPERATION_CODE_OK);
    EXPECT_FALSE(m_workerComponent->HasPlugin("endpoint-plugin"));
}

TEST_F(WorkerComponentTest, RegisterAndExecuteByCatalogId)
{
    ASSERT_TRUE(RegisterPlugin("abc123def456", /*id*/ 42, {"my-func"}));

    dcp::plugin::v1::PluginExecuteRequest req;
    req.set_id(42);
    req.set_algorithm("my-func");
    req.set_payload_json("{}");

    dcp::plugin::v1::PluginExecuteResponse resp;
    ASSERT_TRUE(m_workerComponent->Execute(&req, &resp));
    EXPECT_EQ(resp.code(), 0);
    EXPECT_EQ(m_pluginService->lastRequest.plugin_id(), "abc123def456");
}

TEST_F(WorkerComponentTest, ExecuteUnknownPluginIdFails)
{
    dcp::plugin::v1::PluginExecuteRequest req;
    req.set_plugin_id("not-registered");
    req.set_algorithm("my-func");
    req.set_payload_json("{}");

    dcp::plugin::v1::PluginExecuteResponse resp;
    EXPECT_FALSE(m_workerComponent->Execute(&req, &resp));
    EXPECT_EQ(resp.code(), kPluginErrorUnknownAlgorithm);
}

TEST_F(WorkerComponentTest, ExecuteWithoutRouteTargetFailsEvenWhenCatalogZeroExists)
{
    ASSERT_TRUE(RegisterPlugin("catalog-zero-plugin", 0, {"my-func"}));

    dcp::plugin::v1::PluginExecuteRequest req;
    req.set_algorithm("my-func");
    req.set_payload_json("{}");

    dcp::plugin::v1::PluginExecuteResponse resp;
    EXPECT_FALSE(m_workerComponent->Execute(&req, &resp));
    EXPECT_EQ(resp.code(), kPluginErrorMissingParam);
}

TEST_F(WorkerComponentTest, ListAlgorithmsAfterRegister)
{
    ASSERT_TRUE(RegisterPlugin("abc123def456", /*id*/ -1, {"func-a", "func-b"}));

    auto algorithms = m_workerComponent->ListAlgorithms();
    EXPECT_EQ(algorithms.size(), 2u);
}

TEST_F(WorkerComponentTest, LivePluginSnapshotComesFromLeaseDirectory)
{
    ASSERT_TRUE(RegisterPluginAt("snapshot-plugin", "snapshot-instance", m_pluginPort, 42, {"my-func"}));

    const auto plugins = m_workerComponent->ListLivePluginInfos();
    ASSERT_EQ(1U, plugins.size());
    EXPECT_EQ("snapshot-plugin", plugins[0].plugin_id());
    EXPECT_EQ(ResolveInstanceId("snapshot-instance"), plugins[0].instance_id());
    EXPECT_EQ("127.0.0.1:" + std::to_string(m_pluginPort), plugins[0].advertised_endpoint());
    EXPECT_EQ(42, plugins[0].catalog_id());
    ASSERT_EQ(1, plugins[0].algorithms_size());
    EXPECT_EQ("my-func", plugins[0].algorithms(0));
}

// 层 1：同 pluginId 同 port 重复注册应幂等成功，不破坏既有路由
TEST_F(WorkerComponentTest, ReRegisterSamePortIsIdempotent)
{
    dcp::worker::v1::RegisterPluginResponse firstRegistration;
    dcp::worker::v1::RegisterPluginResponse secondRegistration;
    ASSERT_TRUE(RegisterPluginAt("abc123def456", "same-instance", m_pluginPort, -1, {"my-func"}, &firstRegistration));
    EXPECT_TRUE(RegisterPluginAt("abc123def456", "same-instance", m_pluginPort, -1, {"my-func"}, &secondRegistration));
    EXPECT_EQ(1u, m_workerComponent->GetPluginCount());
    EXPECT_EQ(firstRegistration.lease_ttl_ms(), secondRegistration.lease_ttl_ms());

    // 幂等重注册后仍可正常执行
    dcp::plugin::v1::PluginExecuteRequest req;
    req.set_plugin_id("abc123def456");
    req.set_algorithm("my-func");
    req.set_payload_json("{}");
    dcp::plugin::v1::PluginExecuteResponse resp;
    ASSERT_TRUE(m_workerComponent->Execute(&req, &resp));
    EXPECT_EQ(resp.code(), 0);
}

// 层 2：插件进程死亡后连续两次执行传输失败才驱逐，避免瞬时网络故障误杀
TEST_F(WorkerComponentTest, ExecuteEvictsDeadPluginRoute)
{
    ASSERT_TRUE(RegisterPlugin("abc123def456", /*id*/ -1, {"my-func"}));
    ASSERT_EQ(1u, m_workerComponent->GetPluginCount());

    // 模拟插件进程崩溃：停掉插件 RPC Server
    m_pluginServer->Stop(0);
    m_pluginServer->Join();

    dcp::plugin::v1::PluginExecuteRequest req;
    req.set_plugin_id("abc123def456");
    req.set_algorithm("my-func");
    req.set_payload_json("{}");
    dcp::plugin::v1::PluginExecuteResponse resp;
    // 第一次失败只累计失败次数，路由仍保留
    EXPECT_FALSE(m_workerComponent->Execute(&req, &resp));
    EXPECT_EQ(resp.code(), kPluginErrorTransportError);
    EXPECT_EQ(1u, m_workerComponent->GetPluginCount());

    // 第二次连续失败达到阈值，驱逐该实例
    dcp::plugin::v1::PluginExecuteResponse secondFailureResponse;
    EXPECT_FALSE(m_workerComponent->Execute(&req, &secondFailureResponse));
    EXPECT_EQ(secondFailureResponse.code(), kPluginErrorTransportError);
    EXPECT_EQ(0u, m_workerComponent->GetPluginCount());

    // 死路由已清除，再次执行报 unknown algorithm
    dcp::plugin::v1::PluginExecuteResponse resp2;
    EXPECT_FALSE(m_workerComponent->Execute(&req, &resp2));
    EXPECT_EQ(resp2.code(), kPluginErrorUnknownAlgorithm);
}

TEST_F(WorkerComponentTest, StaleExecuteFailureDoesNotEvictReplacementInstance)
{
    constexpr const char* kPluginId = "replaceable-plugin";
    ASSERT_TRUE(RegisterPluginAt(kPluginId, "instance-old", m_pluginPort, -1, {"my-func"}));

    FakePluginRuntimeService replacementService;
    brpc::Server replacementServer;
    ASSERT_EQ(replacementServer.AddService(&replacementService, brpc::SERVER_DOESNT_OWN_SERVICE), 0);
    brpc::ServerOptions options;
    options.idle_timeout_sec = -1;
    ASSERT_EQ(replacementServer.Start("127.0.0.1:0", &options), 0);
    const int replacementPort = replacementServer.listen_address().port;

    std::atomic<bool> replacementRegistered{false};
    m_pluginService->failExecute = true;
    m_pluginService->onExecute = [&]() {
        replacementRegistered.store(RegisterPluginAt(kPluginId, "instance-new", replacementPort, -1, {"my-func"}),
                                    std::memory_order_release);
    };

    dcp::plugin::v1::PluginExecuteRequest request;
    request.set_plugin_id(kPluginId);
    request.set_algorithm("my-func");
    dcp::plugin::v1::PluginExecuteResponse response;
    EXPECT_FALSE(m_workerComponent->Execute(&request, &response));
    ASSERT_TRUE(replacementRegistered.load(std::memory_order_acquire));
    EXPECT_TRUE(m_workerComponent->HasPlugin(kPluginId));

    // 旧实例第二次失败后才会被驱逐，新实例随后承接请求。
    dcp::plugin::v1::PluginExecuteResponse secondOldResponse;
    EXPECT_FALSE(m_workerComponent->Execute(&request, &secondOldResponse));
    dcp::plugin::v1::PluginExecuteResponse replacementResponse;
    EXPECT_TRUE(m_workerComponent->Execute(&request, &replacementResponse));
    EXPECT_EQ(replacementResponse.result().result().fields().at("value").string_value(), "fake-result");
    EXPECT_EQ(replacementService.lastRequest.plugin_id(), kPluginId);

    replacementServer.Stop(0);
    replacementServer.Join();
}

TEST_F(WorkerComponentTest, StaleHealthFailureDoesNotEvictReplacementInstance)
{
    constexpr const char* kPluginId = "health-replaceable-plugin";
    ASSERT_TRUE(RegisterPluginAt(kPluginId, "instance-old", m_pluginPort, -1, {"my-func"}));

    FakePluginRuntimeService replacementService;
    brpc::Server replacementServer;
    ASSERT_EQ(replacementServer.AddService(&replacementService, brpc::SERVER_DOESNT_OWN_SERVICE), 0);
    brpc::ServerOptions options;
    options.idle_timeout_sec = -1;
    ASSERT_EQ(replacementServer.Start("127.0.0.1:0", &options), 0);
    const int replacementPort = replacementServer.listen_address().port;

    std::atomic<bool> healthCheckEntered{false};
    m_pluginService->healthCode = 1;
    m_pluginService->onHealthCheck = [&]() {
        const bool registered = RegisterPluginAt(kPluginId, "instance-new", replacementPort, -1, {"my-func"});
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

TEST_F(WorkerComponentTest, StaleUnregisterDoesNotRemoveReplacementInstance)
{
    constexpr const char* kPluginId = "unregister-replaceable-plugin";
    ASSERT_TRUE(RegisterPluginAt(kPluginId, "instance-old", m_pluginPort, -1, {"my-func"}));

    FakePluginRuntimeService replacementService;
    brpc::Server replacementServer;
    ASSERT_EQ(replacementServer.AddService(&replacementService, brpc::SERVER_DOESNT_OWN_SERVICE), 0);
    brpc::ServerOptions options;
    options.idle_timeout_sec = -1;
    ASSERT_EQ(replacementServer.Start("127.0.0.1:0", &options), 0);
    const int replacementPort = replacementServer.listen_address().port;
    ASSERT_TRUE(RegisterPluginAt(kPluginId, "instance-new", replacementPort, -1, {"my-func"}));

    dcp::worker::v1::UnregisterPluginRequest unregisterRequest;
    unregisterRequest.set_plugin_id(kPluginId);
    unregisterRequest.set_instance_id(ResolveInstanceId("instance-old"));
    dcp::worker::v1::UnregisterPluginResponse unregisterResponse;
    m_workerComponent->GetRegService()->UnregisterPlugin(nullptr, &unregisterRequest, &unregisterResponse, nullptr);

    EXPECT_EQ(unregisterResponse.status().code(), dcp::v1::OPERATION_CODE_OK);
    EXPECT_TRUE(m_workerComponent->HasPlugin(kPluginId));
    EXPECT_EQ(1U, m_workerComponent->GetPluginCount());

    replacementServer.Stop(0);
    replacementServer.Join();
}

TEST_F(WorkerComponentTest, RenewRequiresMatchingPluginAndInstance)
{
    constexpr const char* kPluginId = "renewable-plugin";
    ASSERT_TRUE(RegisterPluginAt(kPluginId, "renewable-instance", m_pluginPort, -1, {"my-func"}));

    dcp::worker::v1::RenewLeaseRequest renewRequest;
    renewRequest.set_plugin_id(kPluginId);
    renewRequest.set_instance_id(ResolveInstanceId("renewable-instance"));
    dcp::worker::v1::RenewLeaseResponse renewResponse;
    m_workerComponent->GetRegService()->RenewLease(nullptr, &renewRequest, &renewResponse, nullptr);
    EXPECT_EQ(renewResponse.status().code(), dcp::v1::OPERATION_CODE_OK);
    EXPECT_GT(renewResponse.lease_ttl_ms(), 0);

    renewRequest.set_instance_id(GenerateUuidV4());
    dcp::worker::v1::RenewLeaseResponse staleResponse;
    m_workerComponent->GetRegService()->RenewLease(nullptr, &renewRequest, &staleResponse, nullptr);
    EXPECT_EQ(staleResponse.status().code(), dcp::v1::OPERATION_CODE_NOT_FOUND);
    EXPECT_TRUE(m_workerComponent->HasPlugin(kPluginId));
}

TEST_F(WorkerComponentTest, AsyncTaskRemainsBoundToSelectedInstance)
{
    constexpr const char* kPluginId = "async-plugin";
    ASSERT_TRUE(RegisterPluginAt(kPluginId, "instance-a", m_pluginPort, -1, {"calculate"}));

    FakePluginRuntimeService secondService;
    brpc::Server secondServer;
    ASSERT_EQ(0, secondServer.AddService(&secondService, brpc::SERVER_DOESNT_OWN_SERVICE));
    brpc::ServerOptions options;
    options.idle_timeout_sec = -1;
    ASSERT_EQ(0, secondServer.Start("127.0.0.1:0", &options));
    ASSERT_TRUE(RegisterPluginAt(kPluginId, "instance-b", secondServer.listen_address().port, -1, {"calculate"}));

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
    m_workerComponent->GetRegService()->SetPersistCallback(
        [this](const std::string& pluginId, int port, const std::string& version, int catalogId,
               const std::string& modelInfo, const std::vector<std::string>& algorithms, const std::string& type) {
            m_workerComponent->SavePlugin(pluginId, port, version, catalogId, modelInfo, algorithms, type);
        });

    ASSERT_TRUE(RegisterPlugin("abc123def456", /*id*/ 42, {"func-a", "func-b"}));

    auto plugins = m_workerComponent->GetPluginsInfo();
    ASSERT_EQ(1u, plugins.size());
    EXPECT_EQ("abc123def456", plugins[0].plugin_id());
    EXPECT_EQ(42, plugins[0].catalog_id());
    EXPECT_EQ("{}", plugins[0].model_info());
    EXPECT_EQ(2, plugins[0].algorithms_size());
    EXPECT_EQ("func-a", plugins[0].algorithms(0));
    EXPECT_EQ("func-b", plugins[0].algorithms(1));

    // 清理测试产生的 SQLite 文件
    m_workerComponent.reset();
    std::remove("data/plugins.db");
}

TEST_F(WorkerComponentTest, MetadataDeleteDoesNotRemoveLiveRoute)
{
    ASSERT_TRUE(m_workerComponent->InitDatabase());
    m_workerComponent->GetRegService()->SetPersistCallback(
        [this](const std::string& pluginId, int port, const std::string& version, int catalogId,
               const std::string& modelInfo, const std::vector<std::string>& algorithms, const std::string& type) {
            m_workerComponent->SavePlugin(pluginId, port, version, catalogId, modelInfo, algorithms, type);
        });

    ASSERT_TRUE(RegisterPlugin("abc123def456", /*id*/ -1, {"my-func"}));
    ASSERT_EQ(1u, m_workerComponent->GetPluginsInfo().size());

    // 直接从 SQLite 删除（UnregisterPlugin / EvictPlugin 路径）
    m_workerComponent->DeletePlugin("abc123def456");
    EXPECT_EQ(1u, m_workerComponent->GetPluginsInfo().size());
    EXPECT_TRUE(m_workerComponent->HasPlugin("abc123def456"));

    m_workerComponent.reset();
    std::remove("data/plugins.db");
}

TEST_F(WorkerComponentTest, StaleDatabaseRowIsNotReportedAsLivePlugin)
{
    const auto databasePath = (std::filesystem::temp_directory_path() / "dcp_stale_plugin_metadata.db").string();
    std::filesystem::remove(databasePath);
    ASSERT_TRUE(m_workerComponent->InitDatabase(databasePath));
    m_workerComponent->SavePlugin("stale-plugin", 9001, "1.0", 77, "{}", {"calculate"}, "model");

    EXPECT_TRUE(m_workerComponent->GetPluginsInfo().empty());
    EXPECT_FALSE(m_workerComponent->HasPlugin("stale-plugin"));
    m_workerComponent.reset();
    std::filesystem::remove(databasePath);
}

}  // namespace
}  // namespace dcp
