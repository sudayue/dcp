/**
 * @file WorkerAppLifecycleTest.cpp
 * @brief WorkerApp v2 生命周期事务测试
 */

#include <atomic>
#include <chrono>
#include <condition_variable>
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

class FakeMasterControl final : public dcp::master::v2::MasterControlService, public dcp::v1::MasterWorkerControlService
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
    }

    void WorkerHeartbeat(google::protobuf::RpcController*, const dcp::master::v2::WorkerHeartbeatRequest*,
                         dcp::master::v2::WorkerHeartbeatResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard doneGuard(done);
        response->set_registered(true);
    }

    void ReportPlugins(google::protobuf::RpcController*, const dcp::master::v2::ReportPluginsRequest*,
                       dcp::master::v2::ReportPluginsResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard doneGuard(done);
        response->set_success(true);
    }

    void ReportWorkerSnapshot(google::protobuf::RpcController*, const dcp::v1::ReportWorkerSnapshotRequest* request,
                              dcp::v1::ReportWorkerSnapshotResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard doneGuard(done);
        m_snapshotCount.fetch_add(1, std::memory_order_relaxed);
        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_OK);
        response->set_master_epoch("master-test");
        response->set_accepted_revision(request->revision());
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
    std::atomic<int> m_registerCount{0};
    std::atomic<int> m_snapshotCount{0};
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
        ASSERT_EQ(0, m_masterServer.AddService(static_cast<dcp::v1::MasterWorkerControlService*>(&m_master), options));
        ASSERT_EQ(0, m_masterServer.Start("127.0.0.1:0", nullptr));
    }

    void TearDown() override
    {
        m_master.ReleaseRegister();
        m_masterServer.Stop(0);
        m_masterServer.Join();
    }

    WorkerApp::Options Options(const std::string& endpoint = "") const
    {
        WorkerApp::Options options;
        options.masterControlAddress = "127.0.0.1:" + std::to_string(m_masterServer.listen_address().port);
        options.workerEndpoint = endpoint.empty() ? FreeWorkerEndpoint() : endpoint;
        options.masterSession.snapshotInterval = std::chrono::milliseconds(20);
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
