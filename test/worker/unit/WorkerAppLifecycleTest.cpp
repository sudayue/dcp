/**
 * @file WorkerAppLifecycleTest.cpp
 * @brief WorkerApp v2 生命周期事务测试
 */

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <brpc/closure_guard.h>
#include <brpc/server.h>
#include <gtest/gtest.h>
#include <brpc/channel.h>

#include "App/WorkerApp.h"
#include "plugin_runtime_v2.pb.h"
#include "master_control_v2.pb.h"
#include "plugin_registration_v2.pb.h"
#include "worker_execution_v2.pb.h"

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

class FakeMasterControl final : public dcp::master::v2::MasterControlService
{
public:
    void RegisterWorker(google::protobuf::RpcController*, const dcp::master::v2::RegisterWorkerRequest* request,
                        dcp::master::v2::RegisterWorkerResponse* response, google::protobuf::Closure* done) override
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
        response->set_success(m_acceptRegister.load(std::memory_order_acquire));
        response->set_message(response->success() ? "ok" : "注册失败");
        if (response->success()) {
            m_knownToMaster.store(true, std::memory_order_release);
        }
    }

    void WorkerHeartbeat(google::protobuf::RpcController*, const dcp::master::v2::WorkerHeartbeatRequest*,
                         dcp::master::v2::WorkerHeartbeatResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard doneGuard(done);
        response->set_registered(m_knownToMaster.load(std::memory_order_acquire));
    }

    void ReportPlugins(google::protobuf::RpcController*, const dcp::master::v2::ReportPluginsRequest*,
                       dcp::master::v2::ReportPluginsResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard doneGuard(done);
        response->set_success(true);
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

class WorkerAppLifecycleTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        brpc::ServiceOptions options;
        options.ownership = brpc::SERVER_DOESNT_OWN_SERVICE;
        ASSERT_EQ(0,
                  m_masterServer.AddService(static_cast<dcp::master::v2::MasterControlService*>(&m_master), options));
        ASSERT_EQ(0, m_masterServer.Start("127.0.0.1:0", nullptr));
    }

    void TearDown() override
    {
        m_master.ReleaseRegister();
        m_masterServer.Stop(0);
        m_masterServer.Join();
    }

    WorkerApp::Options Options(const std::string& endpoint = "", const std::string& masterAddress = "") const
    {
        WorkerApp::Options options;
        options.masterControlAddress =
            masterAddress.empty() ? "127.0.0.1:" + std::to_string(m_masterServer.listen_address().port) : masterAddress;
        options.workerEndpoint = endpoint.empty() ? FreeWorkerEndpoint() : endpoint;
        options.masterSession.heartbeatInterval = std::chrono::milliseconds(20);
        options.masterSession.rpcTimeoutMs = 200;
        return options;
    }

    void ExpectStageRollback(WorkerApp::StartStage stage, bool registrationExpected)
    {
        auto options = Options();
        options.failStartStage = [stage](WorkerApp::StartStage current) { return current == stage; };
        WorkerApp app(options);
        EXPECT_FALSE(app.Start());
        EXPECT_EQ(WorkerApp::State::kFailed, app.GetState());
        EXPECT_EQ(registrationExpected ? 1 : 0, m_master.m_registerCount.load());
        EXPECT_FALSE(app.Start());
    }

    FakeMasterControl m_master;
    brpc::Server m_masterServer;
};

/** @brief 保留异步响应形成确定的满载屏障，释放后才完成计算 */
class BlockingRuntime final : public dcp::plugin::v2::PluginRuntimeV2Service
{
public:
    ~BlockingRuntime() override { Release(); }

    void Probe(google::protobuf::RpcController*, const dcp::plugin::v2::ProbeRequest*,
               dcp::plugin::v2::ProbeResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard guard(done);
        response->mutable_plugin()->set_type(dcp::common::v2::Plugin::MODEL);
        response->mutable_plugin()->set_id(7);
        response->mutable_plugin()->set_name("满载测试插件");
        response->set_instance_id(INSTANCE_ID);
    }

    void Calculate(google::protobuf::RpcController*, const dcp::plugin::v2::PluginCalculateRequest*,
                   dcp::plugin::v2::PluginCalculateResponse* response, google::protobuf::Closure* done) override
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        ++calls;
        response->set_success(true);
        response->set_data("{}");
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
        }
        for (auto* completion : pending) {
            completion->Run();
        }
    }

    static constexpr const char* INSTANCE_ID = "12345678-1234-4234-8234-123456789abc";
    std::atomic<int> calls{0};

private:
    std::mutex m_mutex;
    std::condition_variable m_condition;
    std::vector<google::protobuf::Closure*> m_pending;
};

TEST_F(WorkerAppLifecycleTest, FullComputeCapacityKeepsControlPlaneAliveBeyondPluginTtl)
{
    BlockingRuntime runtime;
    brpc::Server pluginServer;
    ASSERT_EQ(0, pluginServer.AddService(&runtime, brpc::SERVER_DOESNT_OWN_SERVICE));
    ASSERT_EQ(0, pluginServer.Start("127.0.0.1:0", nullptr));
    const std::string pluginEndpoint = "127.0.0.1:" + std::to_string(pluginServer.listen_address().port);
    auto options = Options();
    options.maxConcurrency = 1;
    options.pluginHeartbeatTimeoutMs = 200;
    options.pluginChannel.rpcTimeoutMs = 5000;
    WorkerApp app(options);
    ASSERT_TRUE(app.Start());
    brpc::Channel channel;
    brpc::ChannelOptions channelOptions;
    channelOptions.timeout_ms = 3000;
    channelOptions.max_retry = 0;
    ASSERT_EQ(0, channel.Init(options.workerEndpoint.c_str(), &channelOptions));
    dcp::worker::v2::PluginRegistrationService_Stub registration(&channel);
    dcp::worker::v2::WorkerExecutionV2Service_Stub execution(&channel);
    dcp::worker::v2::RegisterPluginRequest registrationRequest;
    registrationRequest.mutable_plugin()->set_type(dcp::common::v2::Plugin::MODEL);
    registrationRequest.mutable_plugin()->set_id(7);
    registrationRequest.mutable_plugin()->set_name("满载测试插件");
    registrationRequest.set_endpoint(pluginEndpoint);
    registrationRequest.set_instance_id(BlockingRuntime::INSTANCE_ID);
    const auto registerPlugin = [&] {
        brpc::Controller controller;
        dcp::worker::v2::RegisterPluginResponse response;
        registration.RegisterPlugin(&controller, &registrationRequest, &response, nullptr);
        EXPECT_FALSE(controller.Failed());
        EXPECT_TRUE(response.success());
    };
    registerPlugin();
    brpc::Controller identityController;
    dcp::worker::v2::WorkerProbeRequest identityRequest;
    dcp::worker::v2::WorkerProbeResponse identityResponse;
    execution.WorkerProbe(&identityController, &identityRequest, &identityResponse, nullptr);
    ASSERT_FALSE(identityController.Failed());
    auto calculate = [&] {
        brpc::Controller controller;
        dcp::worker::v2::WorkerCalculateRequest request;
        request.set_expected_instance_id(identityResponse.instance_id());
        request.set_route_key("model/7");
        request.set_data("{}");
        dcp::worker::v2::WorkerCalculateResponse response;
        execution.Calculate(&controller, &request, &response, nullptr);
        EXPECT_FALSE(controller.Failed());
        return response.success();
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
            dcp::worker::v2::PluginHeartbeatRequest heartbeatRequest;
            heartbeatRequest.set_endpoint(pluginEndpoint);
            heartbeatRequest.set_instance_id(BlockingRuntime::INSTANCE_ID);
            dcp::worker::v2::PluginHeartbeatResponse heartbeatResponse;
            registration.PluginHeartbeat(&heartbeatController, &heartbeatRequest, &heartbeatResponse, nullptr);
            EXPECT_FALSE(heartbeatController.Failed());
            EXPECT_TRUE(heartbeatResponse.registered());
            brpc::Controller probeController;
            probeController.set_timeout_ms(100);
            dcp::worker::v2::WorkerProbeRequest probeRequest;
            dcp::worker::v2::WorkerProbeResponse probeResponse;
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

TEST_F(WorkerAppLifecycleTest, WorkerReregistersAfterMasterRestartOnSameAddress)
{
    const int masterPort = [this]() {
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
    ASSERT_EQ(
        0, firstServer.AddService(static_cast<dcp::master::v2::MasterControlService*>(&firstMaster), serviceOptions));
    ASSERT_EQ(0, firstServer.Start(masterPort, nullptr));

    WorkerApp app(Options("", "127.0.0.1:" + std::to_string(masterPort)));
    ASSERT_TRUE(app.Start());
    ASSERT_TRUE(WaitUntil([&firstMaster]() { return firstMaster.m_registerCount.load() >= 1; }));

    // Master 在同一地址重启：心跳失败后自动回退到重新注册。
    firstServer.Stop(0);
    firstServer.Join();
    FakeMasterControl secondMaster;
    brpc::Server secondServer;
    ASSERT_EQ(
        0, secondServer.AddService(static_cast<dcp::master::v2::MasterControlService*>(&secondMaster), serviceOptions));
    ASSERT_EQ(0, secondServer.Start(masterPort, nullptr));

    ASSERT_TRUE(WaitUntil([&secondMaster]() { return secondMaster.m_registerCount.load() >= 1; }));
    app.Stop();
    secondServer.Stop(0);
    secondServer.Join();
}

TEST_F(WorkerAppLifecycleTest, RegistrationFailureRollsBackServer)
{
    m_master.m_acceptRegister.store(false);
    WorkerApp app(Options());
    EXPECT_FALSE(app.Start());
    EXPECT_EQ(WorkerApp::State::kFailed, app.GetState());
}

TEST_F(WorkerAppLifecycleTest, OccupiedEndpointFailsBeforeRegistration)
{
    brpc::Server occupied;
    ASSERT_EQ(0, occupied.Start("127.0.0.1:0", nullptr));
    WorkerApp app(Options("127.0.0.1:" + std::to_string(occupied.listen_address().port)));
    EXPECT_FALSE(app.Start());
    EXPECT_EQ(0, m_master.m_registerCount.load());
    occupied.Stop(0);
    occupied.Join();
}

TEST_F(WorkerAppLifecycleTest, StageFailuresRollbackCompletedWork)
{
    ExpectStageRollback(WorkerApp::StartStage::kMasterSession, false);
}

TEST_F(WorkerAppLifecycleTest, PluginExpiryStageFailureRollsBackSession)
{
    ExpectStageRollback(WorkerApp::StartStage::kPluginExpiryMonitor, true);
}

TEST_F(WorkerAppLifecycleTest, TaskServiceStageFailureRollsBackSession)
{
    ExpectStageRollback(WorkerApp::StartStage::kTaskService, true);
}

TEST_F(WorkerAppLifecycleTest, StopIsIdempotentAndWakesRunLoop)
{
    WorkerApp app(Options());
    ASSERT_TRUE(app.Start());
    std::thread runner([&app]() { app.RunUntilAskedToQuit(); });
    app.Stop();
    app.Stop();
    runner.join();
    EXPECT_EQ(WorkerApp::State::kStopped, app.GetState());
}

TEST_F(WorkerAppLifecycleTest, ConcurrentStopHasSingleLifecycleOwner)
{
    WorkerApp app(Options());
    ASSERT_TRUE(app.Start());
    std::vector<std::thread> threads;
    for (int index = 0; index < 8; ++index) {
        threads.emplace_back([&app]() { app.Stop(); });
    }
    for (auto& thread : threads) {
        thread.join();
    }
    EXPECT_EQ(WorkerApp::State::kStopped, app.GetState());
}

TEST_F(WorkerAppLifecycleTest, StopDuringRegistrationRequestsRollback)
{
    m_master.m_blockRegister = true;
    WorkerApp app(Options());
    std::atomic<bool> startResult{true};
    std::thread starter([&]() { startResult.store(app.Start(), std::memory_order_release); });
    m_master.WaitForRegister();
    std::thread stopper([&app]() { app.Stop(); });
    m_master.ReleaseRegister();
    starter.join();
    stopper.join();
    EXPECT_FALSE(startResult.load(std::memory_order_acquire));
    EXPECT_EQ(WorkerApp::State::kStopped, app.GetState());
}

TEST_F(WorkerAppLifecycleTest, RegistersConfiguredFixedEndpoint)
{
    const std::string endpoint = FreeWorkerEndpoint();
    WorkerApp app(Options(endpoint));
    ASSERT_TRUE(app.Start());
    EXPECT_EQ(endpoint, m_master.LastEndpoint());
    app.Stop();
}

TEST_F(WorkerAppLifecycleTest, RejectsDynamicOrWildcardEndpoint)
{
    WorkerApp dynamic(Options("127.0.0.1:0"));
    EXPECT_FALSE(dynamic.Start());
    WorkerApp wildcard(Options("0.0.0.0:8720"));
    EXPECT_FALSE(wildcard.Start());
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
class ReplaceableRuntime final : public dcp::plugin::v2::PluginRuntimeV2Service
{
public:
    void Probe(google::protobuf::RpcController*, const dcp::plugin::v2::ProbeRequest*,
               dcp::plugin::v2::ProbeResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard guard(done);
        response->mutable_plugin()->set_type(dcp::common::v2::Plugin::MODEL);
        response->mutable_plugin()->set_id(7);
        response->mutable_plugin()->set_name("替换测试插件");
        response->set_instance_id(InstanceId());
    }

    void Calculate(google::protobuf::RpcController*, const dcp::plugin::v2::PluginCalculateRequest*,
                   dcp::plugin::v2::PluginCalculateResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard guard(done);
        response->set_success(true);
        response->set_data("{}");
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
    std::string m_instanceId = "00000000-0000-4000-8000-000000000000";
};

TEST_F(WorkerAppLifecycleTest, ChannelCacheConvergesAfterInstanceChurn)
{
    // DCP-05 回归：验证 WorkerApp **实际装配**的 removedCallback 使 Channel 缓存与目录收敛。
    // 漏接时心跳过期与实例替换不会清缓存，滚动重启会使条目数随轮次单调增长
    ReplaceableRuntime runtime;
    brpc::Server pluginServer;
    ASSERT_EQ(0, pluginServer.AddService(&runtime, brpc::SERVER_DOESNT_OWN_SERVICE));
    ASSERT_EQ(0, pluginServer.Start("127.0.0.1:0", nullptr));
    const std::string pluginEndpoint = "127.0.0.1:" + std::to_string(pluginServer.listen_address().port);

    auto options = Options();
    options.maxConcurrency = 1;
    WorkerApp app(options);
    ASSERT_TRUE(app.Start());
    ASSERT_EQ(0U, app.PluginChannelCount());

    brpc::Channel channel;
    brpc::ChannelOptions channelOptions;
    channelOptions.timeout_ms = 3000;
    channelOptions.max_retry = 0;
    ASSERT_EQ(0, channel.Init(options.workerEndpoint.c_str(), &channelOptions));
    dcp::worker::v2::PluginRegistrationService_Stub registration(&channel);
    dcp::worker::v2::WorkerExecutionV2Service_Stub execution(&channel);

    brpc::Controller identityController;
    dcp::worker::v2::WorkerProbeRequest identityRequest;
    dcp::worker::v2::WorkerProbeResponse identityResponse;
    execution.WorkerProbe(&identityController, &identityRequest, &identityResponse, nullptr);
    ASSERT_FALSE(identityController.Failed());

    // 滚动替换：每轮换新 instanceId 注册，并实际发起一次 Calculate 以建立 Channel
    // （Probe 用局部 Channel 不入缓存，只有 Calculate 会缓存）
    constexpr int kChurnRounds = 20;
    for (int round = 0; round < kChurnRounds; ++round) {
        const std::string instanceId = MakeChurnInstanceId(round);
        runtime.SetInstanceId(instanceId);

        dcp::worker::v2::RegisterPluginRequest registrationRequest;
        registrationRequest.mutable_plugin()->set_type(dcp::common::v2::Plugin::MODEL);
        registrationRequest.mutable_plugin()->set_id(7);
        registrationRequest.mutable_plugin()->set_name("替换测试插件");
        registrationRequest.set_endpoint(pluginEndpoint);
        registrationRequest.set_instance_id(instanceId);
        brpc::Controller registrationController;
        dcp::worker::v2::RegisterPluginResponse registrationResponse;
        registration.RegisterPlugin(&registrationController, &registrationRequest, &registrationResponse, nullptr);
        ASSERT_FALSE(registrationController.Failed()) << "第 " << round << " 轮注册 RPC 失败";
        ASSERT_TRUE(registrationResponse.success())
            << "第 " << round << " 轮注册被拒：" << registrationResponse.message();

        brpc::Controller calculateController;
        dcp::worker::v2::WorkerCalculateRequest calculateRequest;
        calculateRequest.set_expected_instance_id(identityResponse.instance_id());
        calculateRequest.set_route_key("model/7");
        calculateRequest.set_data("{}");
        dcp::worker::v2::WorkerCalculateResponse calculateResponse;
        execution.Calculate(&calculateController, &calculateRequest, &calculateResponse, nullptr);
        ASSERT_FALSE(calculateController.Failed()) << "第 " << round << " 轮计算 RPC 失败";
        EXPECT_TRUE(calculateResponse.success()) << "第 " << round << " 轮计算被拒：" << calculateResponse.message();

        // 稳态下只应保留当前实例的 Channel；容许 1 条余量以吸收移除通知与本轮建立的交错
        EXPECT_LE(app.PluginChannelCount(), 2U) << "第 " << round << " 轮后缓存未收敛";
    }
    EXPECT_LE(app.PluginChannelCount(), 2U);

    app.Stop();
    // 停止路径经 stoppingCallback 清空全部缓存
    EXPECT_EQ(0U, app.PluginChannelCount());
}

}  // namespace
}  // namespace dcp
