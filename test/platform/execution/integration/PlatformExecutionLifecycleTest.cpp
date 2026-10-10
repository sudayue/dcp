#include "support/PluginCapabilitiesTestSupport.h"
/**
 * @file PlatformExecutionLifecycleTest.cpp
 * @brief PlatformApp v3 生命周期事务测试
 */

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <brpc/channel.h>
#include <brpc/closure_guard.h>
#include <brpc/server.h>
#include <gtest/gtest.h>

#include "application/PlatformApp.h"
#include "infra/identity/Uuid.h"
#include "node_control_v6.pb.h"
#include "node_execution_v6.pb.h"
#include "platform/node/PluginPublication.h"
#include "plugin_registration_v6.pb.h"
#include "plugin_runtime_v6.pb.h"
#include "support/ExecutionResultTestSupport.h"
#include "support/PluginAdvertisementTestSupport.h"
#include "task_control_v6.pb.h"
#include "transport/ExecutionV6Codec.h"

namespace dcp {
namespace {

bool WaitUntil(const std::function<bool()>& predicate, std::chrono::milliseconds timeout = std::chrono::seconds(5))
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

std::string FreeWorkerEndpoint()
{
    brpc::Server server;
    if (server.Start("127.0.0.1:0", nullptr) != 0) {
        return {};
    }
    const std::string endpoint = "127.0.0.1:" + std::to_string(server.listen_address().port);
    server.Stop(0);
    server.Join();
    return endpoint;
}

PluginPublication MakeDescriptor(const std::string& displayName)
{
    PluginPublication descriptor;
    descriptor.release.pluginId = "test.lifecycle";
    descriptor.metadata.displayName = displayName;
    descriptor.release.version = "1.0";
    descriptor.release.packageDigest.assign(64, 'a');
    descriptor.operations = {{"echo.copy", {"test.input", 1}, {"test.output", 1}}};
    descriptor.limits.maxInputBytes = 1024;
    descriptor.limits.maxResultBytes = 1024;
    return descriptor;
}

execution::v6::ExecuteRequest MakeRequest(const std::string& nodeInstanceId, const std::string& pluginInstanceId)
{
    execution_contract::BoundExecution invocation;
    invocation.target = {"test.lifecycle", "1.0", std::string(64, 'a')};
    invocation.request = {
        GenerateUuidV4(), "echo.copy", {"test.input", 1, execution_contract::PayloadEncoding::kJson, "{}"}
    };
    invocation.remainingTimeoutMs = 5000;
    invocation.maxResultBytes = 1024;
    const auto root = GenerateUuidV4();
    invocation.binding = {root, root, "11111111-1111-4111-8111-111111111111", nodeInstanceId, pluginInstanceId};
    execution::v6::ExecuteRequest request;
    protocol::v6::WriteInvocation(std::move(invocation), nodeInstanceId, &request);
    return request;
}

void WriteSuccess(
    const execution::v6::ExecuteRequest& request, const std::string& instanceId,
    execution::v6::ExecuteResponse* response
)
{
    std::string error;
    const auto invocation = protocol::v6::ReadInvocation(request, 1024, error);
    ASSERT_TRUE(invocation) << error;
    if (invocation) {
        protocol::v6::WriteOutcome(
            request.request_id(), execution_contract::MakePluginSelection(*invocation), {"test.output", 1}, instanceId,
            dcp::test::CompleteExecutorResult(
                dcp::plugin::ExecutorOutcome::Succeeded("{}"), execution_contract::MakePluginSelection(*invocation),
                {"test.output", 1}, instanceId
            ),
            response
        );
    }
}

class FakeMasterControl final : public dcp::node::v6::NodeControlService, public task::v6::TaskControlService
{
public:
    void RegisterWorker(
        google::protobuf::RpcController*, const dcp::node::v6::RegisterWorkerRequest* request,
        dcp::node::v6::RegisterWorkerResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard doneGuard(done);
        m_registerCount.fetch_add(1, std::memory_order_relaxed);
        {
            std::unique_lock<std::mutex> lock(m_mutex);
            m_lastEndpoint = request->endpoint();
            m_registerEntered = true;
            m_condition.notify_all();
            m_condition.wait(lock, [this]() { return !m_blockRegister || m_releaseRegister; });
        }
        response->set_protocol_version(6);
        response->set_success(m_acceptRegister.load(std::memory_order_acquire));
        response->set_control_instance_id("11111111-1111-4111-8111-111111111111");
        response->set_message(response->success() ? "ok" : "注册失败");
        if (response->success()) {
            m_knownToMaster.store(true, std::memory_order_release);
        }
    }

    void WorkerHeartbeat(
        google::protobuf::RpcController*, const dcp::node::v6::WorkerHeartbeatRequest*,
        dcp::node::v6::WorkerHeartbeatResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard doneGuard(done);
        response->set_protocol_version(6);
        response->set_registered(m_knownToMaster.load(std::memory_order_acquire));
    }

    void ReportPlugins(
        google::protobuf::RpcController*, const dcp::node::v6::ReportPluginsRequest*,
        dcp::node::v6::ReportPluginsResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard doneGuard(done);
        response->set_protocol_version(6);
        response->set_success(true);
    }

    void AuthorizeExecution(
        google::protobuf::RpcController*, const task::v6::AuthorizeExecutionRequest* request,
        task::v6::AuthorizeExecutionResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        response->set_protocol_version(6);
        response->set_authorized(true);
        response->set_remaining_timeout_ms(request->remaining_timeout_ms());
    }
    void ReportExecutionState(
        google::protobuf::RpcController*, const execution::v6::ExecutionStateReport*,
        execution::v6::ExecutionControlResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        response->set_protocol_version(6);
        response->set_accepted(true);
    }

    void WaitForRegister()
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        m_condition.wait(lock, [this]() { return m_registerEntered; });
    }

    void ReleaseRegister()
    {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_releaseRegister = true;
        }
        m_condition.notify_all();
    }

    std::string LastEndpoint() const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_lastEndpoint;
    }

    std::atomic<bool> m_acceptRegister{true};
    std::atomic<bool> m_knownToMaster{false};
    std::atomic<int> m_registerCount{0};
    bool m_blockRegister = false;

private:
    mutable std::mutex m_mutex;
    std::condition_variable m_condition;
    bool m_registerEntered = false;
    bool m_releaseRegister = false;
    std::string m_lastEndpoint;
};

class PlatformExecutionLifecycleTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        brpc::ServiceOptions options;
        options.ownership = brpc::SERVER_DOESNT_OWN_SERVICE;
        ASSERT_EQ(0, m_masterServer.AddService(static_cast<dcp::node::v6::NodeControlService*>(&m_master), options));
        ASSERT_EQ(0, m_masterServer.AddService(static_cast<task::v6::TaskControlService*>(&m_master), options));
        ASSERT_EQ(0, m_masterServer.Start("127.0.0.1:0", nullptr));
    }

    void TearDown() override
    {
        m_master.ReleaseRegister();
        m_masterServer.Stop(0);
        m_masterServer.Join();
    }

    PlatformOptions Options(const std::string& endpoint = "", const std::string& controlEndpoint = "") const
    {
        PlatformOptions options;
        options.role = PlatformRole::kExecution;
        options.controlEndpoint = controlEndpoint.empty()
                                      ? "127.0.0.1:" + std::to_string(m_masterServer.listen_address().port)
                                      : controlEndpoint;
        options.rpcEndpoint = endpoint.empty() ? FreeWorkerEndpoint() : endpoint;
        options.registration.heartbeatInterval = std::chrono::milliseconds(20);
        options.nodeControlRpc.rpcTimeoutMs = 200;
        return options;
    }

    void ExpectStageRollback(PlatformStartStage stage)
    {
        auto options = Options();
        options.failStartStage = [stage](PlatformStartStage current) { return current == stage; };
        PlatformApp app(options);
        EXPECT_FALSE(app.Start());
        EXPECT_FALSE(app.IsRunning());
        EXPECT_EQ(0, m_master.m_registerCount.load());
        EXPECT_FALSE(app.Start());
    }

    FakeMasterControl m_master;
    brpc::Server m_masterServer;
};

/** @brief 保留异步响应形成确定的满载屏障，释放后才完成计算 */
class BlockingRuntime final : public dcp::plugin::v6::PluginRuntimeService
{
public:
    ~BlockingRuntime() override { Release(); }

    void Probe(
        google::protobuf::RpcController*, const dcp::plugin::v6::ProbeRequest*,
        dcp::plugin::v6::ProbeResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        protocol::v6::WriteAdvertisement(
            dcp::test::AdvertisePublication(MakeDescriptor("满载测试插件")), response->mutable_plugin()
        );
        response->set_protocol_version(6);
        response->set_instance_name("测试实例");
        response->set_instance_id(kInstanceId);
    }

    void Execute(
        google::protobuf::RpcController*, const execution::v6::ExecuteRequest* request,
        execution::v6::ExecuteResponse* response, google::protobuf::Closure* done
    ) override
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        ++calls;
        m_tasks.insert(request->binding().task_id());
        WriteSuccess(*request, kInstanceId, response);
        m_pending.push_back(done);
        m_condition.notify_all();
    }

    bool WaitForExecution()
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        return m_condition.wait_for(lock, std::chrono::seconds(2), [&] { return !m_pending.empty(); });
    }

    void Release()
    {
        std::vector<google::protobuf::Closure*> pending;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            pending.swap(m_pending);
            m_releasing = true;
        }
        for (auto* completion : pending) {
            completion->Run();
        }
        std::lock_guard<std::mutex> lock(m_mutex);
        m_releasing = false;
    }

    void QueryExecutionState(
        google::protobuf::RpcController*, const execution::v6::ExecutionControlRequest* request,
        execution::v6::ExecutionStateResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        std::lock_guard<std::mutex> lock(m_mutex);
        response->set_protocol_version(6);
        response->set_known(m_tasks.count(request->task_id()) != 0);
        if (response->known()) {
            protocol::v6::WriteExecutionState(
                {request->task_id(),
                 m_pending.empty() && !m_releasing ? execution_contract::ExecutionPhase::kDrained
                                                   : execution_contract::ExecutionPhase::kAccepted,
                 {},
                 {},
                 {}},
                response->mutable_state()
            );
        }
    }
    static constexpr const char* kInstanceId = "12345678-1234-4234-8234-123456789abc";
    std::atomic<int> calls{0};

private:
    std::mutex m_mutex;
    std::condition_variable m_condition;
    std::vector<google::protobuf::Closure*> m_pending;
    std::set<std::string> m_tasks;
    bool m_releasing = false;
};

TEST_F(PlatformExecutionLifecycleTest, FullComputeCapacityKeepsControlPlaneAliveBeyondPluginTtl)
{
    BlockingRuntime runtime;
    brpc::Server pluginServer;
    ASSERT_EQ(0, pluginServer.AddService(&runtime, brpc::SERVER_DOESNT_OWN_SERVICE));
    ASSERT_EQ(0, pluginServer.Start("127.0.0.1:0", nullptr));
    const std::string pluginEndpoint = "127.0.0.1:" + std::to_string(pluginServer.listen_address().port);
    auto options = Options();
    options.maxLiveSessions = 1;
    options.pluginHeartbeatTimeout = std::chrono::milliseconds(200);
    options.pluginRpc.rpcTimeoutMs = 5000;
    PlatformApp app(options);
    ASSERT_TRUE(app.Start());
    brpc::Channel channel;
    brpc::ChannelOptions channelOptions;
    channelOptions.timeout_ms = 3000;
    channelOptions.max_retry = 0;
    ASSERT_EQ(0, channel.Init(options.rpcEndpoint.c_str(), &channelOptions));
    dcp::node::v6::PluginRegistrationService_Stub registration(&channel);
    dcp::node::v6::NodeExecutionService_Stub execution(&channel);
    dcp::node::v6::RegisterPluginRequest registrationRequest;
    protocol::v6::WriteAdvertisement(
        dcp::test::AdvertisePublication(MakeDescriptor("满载测试插件")), registrationRequest.mutable_plugin()
    );
    registrationRequest.set_protocol_version(6);
    registrationRequest.set_instance_name("测试实例");
    registrationRequest.set_endpoint(pluginEndpoint);
    registrationRequest.set_instance_id(BlockingRuntime::kInstanceId);
    const auto registerPlugin = [&] {
        brpc::Controller controller;
        dcp::node::v6::RegisterPluginResponse response;
        registration.RegisterPlugin(&controller, &registrationRequest, &response, nullptr);
        EXPECT_FALSE(controller.Failed());
        EXPECT_TRUE(response.success());
    };
    registerPlugin();
    brpc::Controller identityController;
    dcp::node::v6::WorkerProbeRequest identityRequest;
    identityRequest.set_protocol_version(6);
    dcp::node::v6::WorkerProbeResponse identityResponse;
    execution.WorkerProbe(&identityController, &identityRequest, &identityResponse, nullptr);
    ASSERT_FALSE(identityController.Failed());
    auto calculate = [&] {
        brpc::Controller controller;
        auto request = MakeRequest(identityResponse.instance_id(), BlockingRuntime::kInstanceId);
        execution::v6::ExecuteResponse response;
        execution.Execute(&controller, &request, &response, nullptr);
        EXPECT_FALSE(controller.Failed());
        return response.has_result();
    };
    auto running = std::async(std::launch::async, calculate);
    const bool entered = runtime.WaitForExecution();
    EXPECT_TRUE(entered);
    if (entered) {
        // 超过 TTL 和一次过期扫描，始终以未释放的执行屏障确认满载。
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(1200);
        do {
            brpc::Controller heartbeatController;
            heartbeatController.set_timeout_ms(100);
            dcp::node::v6::PluginHeartbeatRequest heartbeatRequest;
            heartbeatRequest.set_protocol_version(6);
            heartbeatRequest.set_endpoint(pluginEndpoint);
            heartbeatRequest.set_instance_id(BlockingRuntime::kInstanceId);
            dcp::node::v6::PluginHeartbeatResponse heartbeatResponse;
            registration.PluginHeartbeat(&heartbeatController, &heartbeatRequest, &heartbeatResponse, nullptr);
            EXPECT_FALSE(heartbeatController.Failed());
            EXPECT_TRUE(heartbeatResponse.registered());
            brpc::Controller probeController;
            probeController.set_timeout_ms(100);
            dcp::node::v6::WorkerProbeRequest probeRequest;
            probeRequest.set_protocol_version(6);
            dcp::node::v6::WorkerProbeResponse probeResponse;
            execution.WorkerProbe(&probeController, &probeRequest, &probeResponse, nullptr);
            EXPECT_FALSE(probeController.Failed());
            EXPECT_EQ(1U, probeResponse.capacity());
            EXPECT_EQ(std::future_status::timeout, running.wait_for(std::chrono::milliseconds(20)));
        } while (std::chrono::steady_clock::now() < deadline);
        registerPlugin();
        const auto start = std::chrono::steady_clock::now();
        EXPECT_FALSE(calculate());
        EXPECT_LT(std::chrono::steady_clock::now() - start, std::chrono::milliseconds(500));
        EXPECT_EQ(1, runtime.calls.load());
    }
    runtime.Release();
    EXPECT_TRUE(running.get());
    app.Stop();
    pluginServer.Stop(0);
    pluginServer.Join();
}

TEST_F(PlatformExecutionLifecycleTest, WorkerReregistersAfterMasterRestartOnSameAddress)
{
    const int masterPort = []() {
        brpc::Server probe;
        EXPECT_EQ(0, probe.Start("127.0.0.1:0", nullptr));
        const int port = probe.listen_address().port;
        probe.Stop(0);
        probe.Join();
        return port;
    }();

    FakeMasterControl firstMaster;
    brpc::Server firstServer;
    brpc::ServiceOptions serviceOptions;
    serviceOptions.ownership = brpc::SERVER_DOESNT_OWN_SERVICE;
    ASSERT_EQ(0, firstServer.AddService(static_cast<dcp::node::v6::NodeControlService*>(&firstMaster), serviceOptions));
    ASSERT_EQ(0, firstServer.Start(masterPort, nullptr));

    PlatformApp app(Options("", "127.0.0.1:" + std::to_string(masterPort)));
    ASSERT_TRUE(app.Start());
    ASSERT_TRUE(WaitUntil([&firstMaster]() { return firstMaster.m_registerCount.load() >= 1; }));

    // Master 在同一地址重启：心跳失败后自动回退到重新注册。
    firstServer.Stop(0);
    firstServer.Join();
    FakeMasterControl secondMaster;
    brpc::Server secondServer;
    ASSERT_EQ(
        0, secondServer.AddService(static_cast<dcp::node::v6::NodeControlService*>(&secondMaster), serviceOptions)
    );
    ASSERT_EQ(0, secondServer.Start(masterPort, nullptr));

    ASSERT_TRUE(WaitUntil([&secondMaster]() { return secondMaster.m_registerCount.load() >= 1; }));
    app.Stop();
    secondServer.Stop(0);
    secondServer.Join();
}

TEST_F(PlatformExecutionLifecycleTest, RegistrationFailureRollsBackServer)
{
    m_master.m_acceptRegister.store(false);
    PlatformApp app(Options());
    EXPECT_FALSE(app.Start());
    EXPECT_FALSE(app.IsRunning());
}

TEST_F(PlatformExecutionLifecycleTest, OccupiedEndpointFailsBeforeRegistration)
{
    brpc::Server occupied;
    ASSERT_EQ(0, occupied.Start("127.0.0.1:0", nullptr));
    PlatformApp app(Options("127.0.0.1:" + std::to_string(occupied.listen_address().port)));
    EXPECT_FALSE(app.Start());
    EXPECT_EQ(0, m_master.m_registerCount.load());
    occupied.Stop(0);
    occupied.Join();
}

TEST_F(PlatformExecutionLifecycleTest, StageFailuresRollbackCompletedWork)
{
    ExpectStageRollback(PlatformStartStage::kRegistration);
}

TEST_F(PlatformExecutionLifecycleTest, PluginExpiryStageFailureRollsBackSession)
{
    ExpectStageRollback(PlatformStartStage::kPluginDirectory);
}

TEST_F(PlatformExecutionLifecycleTest, TaskServiceStageFailureRollsBackSession)
{
    ExpectStageRollback(PlatformStartStage::kTaskService);
}

TEST_F(PlatformExecutionLifecycleTest, StopIsIdempotentAndWakesRunLoop)
{
    PlatformApp app(Options());
    ASSERT_TRUE(app.Start());
    std::thread runner([&app]() { app.RunUntilAskedToQuit(); });
    app.Stop();
    app.Stop();
    runner.join();
    EXPECT_FALSE(app.IsRunning());
}

TEST_F(PlatformExecutionLifecycleTest, ConcurrentStopHasSingleLifecycleOwner)
{
    PlatformApp app(Options());
    ASSERT_TRUE(app.Start());
    std::vector<std::thread> threads;
    for (int index = 0; index < 8; ++index) {
        threads.emplace_back([&app]() { app.Stop(); });
    }
    for (auto& thread : threads) {
        thread.join();
    }
    EXPECT_FALSE(app.IsRunning());
}

TEST_F(PlatformExecutionLifecycleTest, StopWaitsForRegistrationBeforeDrain)
{
    m_master.m_blockRegister = true;
    PlatformApp app(Options());
    std::atomic<bool> startResult{true};
    std::thread starter([&]() { startResult.store(app.Start(), std::memory_order_release); });
    m_master.WaitForRegister();
    std::thread stopper([&app]() { app.Stop(); });
    m_master.ReleaseRegister();
    starter.join();
    stopper.join();
    EXPECT_TRUE(startResult.load(std::memory_order_acquire));
    EXPECT_FALSE(app.IsRunning());
}

TEST_F(PlatformExecutionLifecycleTest, RegistersConfiguredFixedEndpoint)
{
    const std::string endpoint = FreeWorkerEndpoint();
    PlatformApp app(Options(endpoint));
    ASSERT_TRUE(app.Start());
    EXPECT_EQ(endpoint, m_master.LastEndpoint());
    app.Stop();
}

TEST_F(PlatformExecutionLifecycleTest, RejectsDynamicOrWildcardEndpoint)
{
    EXPECT_THROW(PlatformApp dynamic(Options("127.0.0.1:0")), std::runtime_error);
    EXPECT_THROW(PlatformApp wildcard(Options("0.0.0.0:8720")), std::runtime_error);
    EXPECT_EQ(0, m_master.m_registerCount.load());
}

/**
 * @brief 生成合法 UUID v4 形式的 instanceId
 *
 * 注册入口要求 instance_id 为 36 位小写十六进制 UUID，且 version 位（下标 14）为 '4'、
 * variant 位（下标 19）为 '8'～'b'（见 common/Identity/Uuid.cpp），因此不能直接用序号拼接。
 */
std::string MakeChurnInstanceId(int round)
{
    char buffer[40];
    std::snprintf(buffer, sizeof(buffer), "%08d-0000-4000-8000-%012d", round, round);
    return std::string(buffer);
}

/** @brief Probe 返回可变 instance_id 的假插件运行时，用于驱动实例替换 */
class ReplaceableRuntime final : public dcp::plugin::v6::PluginRuntimeService
{
public:
    void Probe(
        google::protobuf::RpcController*, const dcp::plugin::v6::ProbeRequest*,
        dcp::plugin::v6::ProbeResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        protocol::v6::WriteAdvertisement(
            dcp::test::AdvertisePublication(MakeDescriptor("替换测试插件")), response->mutable_plugin()
        );
        response->set_protocol_version(6);
        response->set_instance_name("测试实例");
        response->set_instance_id(InstanceId());
    }

    void Execute(
        google::protobuf::RpcController*, const execution::v6::ExecuteRequest* request,
        execution::v6::ExecuteResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        const auto taskId = request->binding().task_id();
        WriteSuccess(*request, InstanceId(), response);
        guard.release()->Run();
        std::lock_guard<std::mutex> lock(m_mutex);
        m_drained.insert(taskId);
    }

    void QueryExecutionState(
        google::protobuf::RpcController*, const execution::v6::ExecutionControlRequest* request,
        execution::v6::ExecutionStateResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        std::lock_guard<std::mutex> lock(m_mutex);
        response->set_protocol_version(6);
        response->set_known(m_drained.count(request->task_id()) != 0);
        if (response->known()) {
            protocol::v6::WriteExecutionState(
                {request->task_id(), execution_contract::ExecutionPhase::kDrained, {}, {}, {}},
                response->mutable_state()
            );
        }
    }
    void SetInstanceId(std::string instanceId)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_instanceId = std::move(instanceId);
    }

    std::string InstanceId() const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_instanceId;
    }

private:
    mutable std::mutex m_mutex;
    std::set<std::string> m_drained;
    std::string m_instanceId = "00000000-0000-4000-8000-000000000000";
};

TEST_F(PlatformExecutionLifecycleTest, ChannelCacheConvergesAfterInstanceChurn)
{
    // DCP-05 回归：验证 PlatformApp **实际装配**的 removedCallback 使 Channel 缓存与目录收敛。
    // 漏接时心跳过期与实例替换不会清缓存，滚动重启会使条目数随轮次单调增长
    ReplaceableRuntime runtime;
    brpc::Server pluginServer;
    ASSERT_EQ(0, pluginServer.AddService(&runtime, brpc::SERVER_DOESNT_OWN_SERVICE));
    ASSERT_EQ(0, pluginServer.Start("127.0.0.1:0", nullptr));
    const std::string pluginEndpoint = "127.0.0.1:" + std::to_string(pluginServer.listen_address().port);

    auto options = Options();
    options.maxLiveSessions = 1;
    PlatformApp app(options);
    ASSERT_TRUE(app.Start());
    ASSERT_EQ(0U, app.PluginChannelCount());

    brpc::Channel channel;
    brpc::ChannelOptions channelOptions;
    channelOptions.timeout_ms = 3000;
    channelOptions.max_retry = 0;
    ASSERT_EQ(0, channel.Init(options.rpcEndpoint.c_str(), &channelOptions));
    dcp::node::v6::PluginRegistrationService_Stub registration(&channel);
    dcp::node::v6::NodeExecutionService_Stub execution(&channel);

    brpc::Controller identityController;
    dcp::node::v6::WorkerProbeRequest identityRequest;
    identityRequest.set_protocol_version(6);
    dcp::node::v6::WorkerProbeResponse identityResponse;
    execution.WorkerProbe(&identityController, &identityRequest, &identityResponse, nullptr);
    ASSERT_FALSE(identityController.Failed());

    // 滚动替换：每轮换新 instanceId 注册，并实际发起一次 Calculate 以建立 Channel
    // （Probe 用局部 Channel 不入缓存，只有 Calculate 会缓存）
    constexpr int kChurnRounds = 20;
    for (int round = 0; round < kChurnRounds; ++round) {
        const std::string instanceId = MakeChurnInstanceId(round);
        runtime.SetInstanceId(instanceId);

        dcp::node::v6::RegisterPluginRequest registrationRequest;
        protocol::v6::WriteAdvertisement(
            dcp::test::AdvertisePublication(MakeDescriptor("替换测试插件")), registrationRequest.mutable_plugin()
        );
        registrationRequest.set_protocol_version(6);
        registrationRequest.set_instance_name("测试实例");
        registrationRequest.set_endpoint(pluginEndpoint);
        registrationRequest.set_instance_id(instanceId);
        brpc::Controller registrationController;
        dcp::node::v6::RegisterPluginResponse registrationResponse;
        registration.RegisterPlugin(&registrationController, &registrationRequest, &registrationResponse, nullptr);
        ASSERT_FALSE(registrationController.Failed()) << "第 " << round << " 轮注册 RPC 失败";
        ASSERT_TRUE(registrationResponse.success())
            << "第 " << round << " 轮注册被拒：" << registrationResponse.message();

        brpc::Controller calculateController;
        auto calculateRequest = MakeRequest(identityResponse.instance_id(), instanceId);
        execution::v6::ExecuteResponse calculateResponse;
        execution.Execute(&calculateController, &calculateRequest, &calculateResponse, nullptr);
        ASSERT_FALSE(calculateController.Failed()) << "第 " << round << " 轮计算 RPC 失败";
        EXPECT_TRUE(calculateResponse.has_result())
            << "第 " << round << " 轮计算被拒：" << calculateResponse.error().message();

        // 替身必须先证明旧代次的响应尾部已经退出，节点才允许在替换后停止查询旧实例。
        ASSERT_TRUE(WaitUntil([&] { return app.ExecutionStates().empty(); }));
        // 稳态下只应保留当前实例的 Channel；容许 1 条余量以吸收移除通知与本轮建立的交错
        EXPECT_LE(app.PluginChannelCount(), 2U) << "第 " << round << " 轮后缓存未收敛";
    }
    EXPECT_LE(app.PluginChannelCount(), 2U);

    ASSERT_TRUE(app.Stop());
    // 停止路径经 stoppingCallback 清空全部缓存
    EXPECT_EQ(0U, app.PluginChannelCount());
}

}  // namespace
}  // namespace dcp
