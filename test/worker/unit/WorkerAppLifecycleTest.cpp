/**
 * @file WorkerAppLifecycleTest.cpp
 * @brief WorkerApp v2 生命周期事务测试
 */

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <brpc/closure_guard.h>
#include <brpc/server.h>
#include <gtest/gtest.h>

#include "App/WorkerApp.h"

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

}  // namespace
}  // namespace dcp
