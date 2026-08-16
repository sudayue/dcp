/**
 * @file WorkerAppLifecycleTest.cpp
 * @brief WorkerApp 生命周期事务单元测试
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

#include <brpc/closure_guard.h>
#include <brpc/server.h>
#include <gtest/gtest.h>

#include "App/WorkerApp.h"
#include "master_control_v2.pb.h"
#include "worker_control.pb.h"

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

std::string FreeWorkerEndpoint()
{
    brpc::Server server;
    EXPECT_EQ(0, server.Start("127.0.0.1:0", nullptr));
    const std::string endpoint = "127.0.0.1:" + std::to_string(server.listen_address().port);
    server.Stop(0);
    server.Join();
    return endpoint;
}

class FakeMasterControlService final : public dcp::v1::MasterWorkerControlService,
                                       public dcp::master::v2::MasterControlService
{
public:
    void RegisterWorker(google::protobuf::RpcController*, const dcp::master::v2::RegisterWorkerRequest* request,
                        dcp::master::v2::RegisterWorkerResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard doneGuard(done);
        registerCount.fetch_add(1);
        {
            std::unique_lock<std::mutex> lock(registerMutex);
            lastRegisterEndpoint = request->endpoint();
            registerEntered = true;
            registerCondition.notify_all();
            registerCondition.wait(lock, [this]() { return !blockRegister || allowRegisterToReturn; });
        }
        response->set_success(registerCode == 0);
        response->set_message(registerCode == 0 ? "ok" : "注册失败");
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

    void RegisterWorker(google::protobuf::RpcController*, const dcp::v1::RegisterWorkerRequest* request,
                        dcp::v1::RegisterWorkerResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard doneGuard(done);
        registerCount.fetch_add(1);
        {
            std::unique_lock<std::mutex> lock(registerMutex);
            lastRegisterEndpoint = request->endpoint();
            registerEntered = true;
            registerCondition.notify_all();
            registerCondition.wait(lock, [this]() { return !blockRegister || allowRegisterToReturn; });
        }
        response->set_code(registerCode);
        response->set_message(registerCode == 0 ? "ok" : "注册失败");
        response->set_master_epoch("master-test");
        response->set_disposition(registerCode == 0 ? dcp::v1::REGISTER_WORKER_DISPOSITION_ACCEPTED
                                                    : dcp::v1::REGISTER_WORKER_DISPOSITION_UNSPECIFIED);
    }

    void UnregisterWorker(google::protobuf::RpcController*, const dcp::v1::UnregisterWorkerRequest*,
                          dcp::v1::UnregisterWorkerResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard doneGuard(done);
        snapshotCountAtUnregister.store(snapshotCount.load());
        unregisterCount.fetch_add(1);
        response->set_code(0);
        response->set_message("ok");
    }

    void ReportWorkerSnapshot(google::protobuf::RpcController*, const dcp::v1::ReportWorkerSnapshotRequest* request,
                              dcp::v1::ReportWorkerSnapshotResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard doneGuard(done);
        snapshotCount.fetch_add(1);
        {
            std::unique_lock<std::mutex> lock(snapshotMutex);
            snapshotEntered = true;
            snapshotCondition.notify_all();
            snapshotCondition.wait(lock, [this]() { return !blockSnapshot || allowSnapshotToReturn; });
        }
        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_OK);
        response->set_master_epoch("master-test");
        response->set_accepted_revision(request->revision());
    }

    void ReportJobEvent(google::protobuf::RpcController*, const dcp::v1::ReportJobEventRequest*,
                        dcp::v1::ReportJobEventResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard doneGuard(done);
        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_OK);
    }

    void WaitForRegisterEntry()
    {
        std::unique_lock<std::mutex> lock(registerMutex);
        registerCondition.wait(lock, [this]() { return registerEntered; });
    }

    void ReleaseRegister()
    {
        {
            std::lock_guard<std::mutex> lock(registerMutex);
            allowRegisterToReturn = true;
        }
        registerCondition.notify_all();
    }

    void WaitForSnapshotEntry()
    {
        std::unique_lock<std::mutex> lock(snapshotMutex);
        snapshotCondition.wait(lock, [this]() { return snapshotEntered; });
    }

    void ReleaseSnapshot()
    {
        {
            std::lock_guard<std::mutex> lock(snapshotMutex);
            allowSnapshotToReturn = true;
        }
        snapshotCondition.notify_all();
    }

    std::string LastRegisterEndpoint()
    {
        std::lock_guard<std::mutex> lock(registerMutex);
        return lastRegisterEndpoint;
    }

    std::atomic<int> registerCount{0};
    std::atomic<int> unregisterCount{0};
    std::atomic<int> snapshotCount{0};
    std::atomic<int> snapshotCountAtUnregister{0};
    int registerCode = 0;
    std::string lastRegisterEndpoint;
    bool blockRegister = false;
    std::mutex registerMutex;
    std::condition_variable registerCondition;
    bool registerEntered = false;
    bool allowRegisterToReturn = false;
    bool blockSnapshot = false;
    std::mutex snapshotMutex;
    std::condition_variable snapshotCondition;
    bool snapshotEntered = false;
    bool allowSnapshotToReturn = false;
};

class WorkerAppLifecycleTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        ASSERT_EQ(0, m_masterServer.AddService(static_cast<dcp::v1::MasterWorkerControlService*>(&m_masterService),
                                               brpc::SERVER_DOESNT_OWN_SERVICE));
        ASSERT_EQ(0, m_masterServer.AddService(static_cast<dcp::master::v2::MasterControlService*>(&m_masterService),
                                               brpc::SERVER_DOESNT_OWN_SERVICE));
        brpc::ServerOptions options;
        options.idle_timeout_sec = -1;
        ASSERT_EQ(0, m_masterServer.Start("127.0.0.1:0", &options));
    }

    void TearDown() override
    {
        m_masterService.ReleaseRegister();
        m_masterService.ReleaseSnapshot();
        m_masterServer.Stop(0);
        m_masterServer.Join();
    }

    WorkerApp::Options MakeOptions(const std::string& workerEndpoint = "") const
    {
        WorkerApp::Options options;
        options.masterControlAddress = "127.0.0.1:" + std::to_string(m_masterServer.listen_address().port);
        options.workerEndpoint = workerEndpoint.empty() ? FreeWorkerEndpoint() : workerEndpoint;
        options.healthProbeIntervalMs = 20;
        return options;
    }

    void ExpectInjectedStageRollback(WorkerApp::StartStage failedStage, bool expectRegistration)
    {
        WorkerApp::Options options = MakeOptions();
        options.failStartStage = [failedStage](WorkerApp::StartStage stage) { return stage == failedStage; };
        const int registrationsBefore = m_masterService.registerCount.load();
        const int unregistersBefore = m_masterService.unregisterCount.load();
        WorkerApp app(options);

        EXPECT_FALSE(app.Start());
        EXPECT_EQ(WorkerApp::State::kFailed, app.GetState());
        const int expectedDelta = expectRegistration ? 1 : 0;
        EXPECT_EQ(registrationsBefore + expectedDelta, m_masterService.registerCount.load());
        EXPECT_EQ(unregistersBefore + expectedDelta, m_masterService.unregisterCount.load());
        EXPECT_FALSE(app.Start());
    }

    FakeMasterControlService m_masterService;
    brpc::Server m_masterServer;
};

TEST_F(WorkerAppLifecycleTest, RegistrationFailureRollsBackServerAndCannotRestart)
{
    m_masterService.registerCode = 1;
    WorkerApp app(MakeOptions());

    EXPECT_FALSE(app.Start());
    EXPECT_EQ(WorkerApp::State::kFailed, app.GetState());
    EXPECT_FALSE(app.Start());
    app.Stop();
    EXPECT_EQ(0, m_masterService.unregisterCount.load());
}

TEST_F(WorkerAppLifecycleTest, ServerStartFailureLeavesFailedAppWithoutRegistration)
{
    brpc::Server occupiedServer;
    ASSERT_EQ(0, occupiedServer.Start("127.0.0.1:0", nullptr));
    const std::string occupiedEndpoint = "127.0.0.1:" + std::to_string(occupiedServer.listen_address().port);
    WorkerApp app(MakeOptions(occupiedEndpoint));

    EXPECT_FALSE(app.Start());
    EXPECT_EQ(WorkerApp::State::kFailed, app.GetState());
    EXPECT_EQ(0, m_masterService.registerCount.load());

    occupiedServer.Stop(0);
    occupiedServer.Join();
}

TEST_F(WorkerAppLifecycleTest, MasterSessionStartFailureSkipsRegistration)
{
    ExpectInjectedStageRollback(WorkerApp::StartStage::kMasterSession, false);
}

TEST_F(WorkerAppLifecycleTest, HealthProbeStartFailureRollsBackEarlierStages)
{
    ExpectInjectedStageRollback(WorkerApp::StartStage::kHealthProbe, true);
}

TEST_F(WorkerAppLifecycleTest, TaskMonitorStartFailureRollsBackEarlierStages)
{
    ExpectInjectedStageRollback(WorkerApp::StartStage::kTaskMonitor, true);
}

TEST_F(WorkerAppLifecycleTest, StartExceptionRollsBackRegisteredSession)
{
    WorkerApp::Options options = MakeOptions();
    options.failStartStage = [](WorkerApp::StartStage stage) {
        if (stage == WorkerApp::StartStage::kHealthProbe) {
            throw std::runtime_error("injected start exception");
        }
        return false;
    };
    WorkerApp app(options);

    EXPECT_FALSE(app.Start());
    EXPECT_EQ(WorkerApp::State::kFailed, app.GetState());
    EXPECT_EQ(1, m_masterService.registerCount.load());
    EXPECT_EQ(1, m_masterService.unregisterCount.load());
    app.Stop();
}

TEST_F(WorkerAppLifecycleTest, StopWhileRunIsBlockedWakesPromptly)
{
    WorkerApp app(MakeOptions());
    ASSERT_TRUE(app.Start());
    std::thread runThread([&app]() { app.RunUntilAskedToQuit(); });

    const auto stopStartedAt = std::chrono::steady_clock::now();
    app.Stop();
    runThread.join();
    const auto elapsed = std::chrono::steady_clock::now() - stopStartedAt;

    EXPECT_EQ(WorkerApp::State::kStopped, app.GetState());
    EXPECT_LT(elapsed, std::chrono::milliseconds(500));
}

TEST_F(WorkerAppLifecycleTest, ConcurrentStopHasSingleUnregisterOwner)
{
    WorkerApp app(MakeOptions());
    ASSERT_TRUE(app.Start());
    std::vector<std::thread> stopThreads;
    for (int index = 0; index < 8; ++index) {
        stopThreads.emplace_back([&app]() { app.Stop(); });
    }
    for (auto& stopThread : stopThreads) {
        stopThread.join();
    }

    EXPECT_EQ(WorkerApp::State::kStopped, app.GetState());
    EXPECT_EQ(1, m_masterService.unregisterCount.load());
    EXPECT_FALSE(app.Start());
}

TEST_F(WorkerAppLifecycleTest, UnregisterOccursAfterSnapshotThreadJoin)
{
    m_masterService.blockSnapshot = true;
    WorkerApp app(MakeOptions());
    ASSERT_TRUE(app.Start());
    m_masterService.WaitForSnapshotEntry();
    std::thread stopThread([&app]() { app.Stop(); });
    const bool stoppingObserved =
        WaitUntil([&app]() { return app.GetState() == WorkerApp::State::kStopping; }, std::chrono::milliseconds(200));

    EXPECT_EQ(0, m_masterService.unregisterCount.load());
    m_masterService.ReleaseSnapshot();
    stopThread.join();

    EXPECT_TRUE(stoppingObserved);
    EXPECT_EQ(1, m_masterService.unregisterCount.load());
    EXPECT_EQ(m_masterService.snapshotCountAtUnregister.load(), m_masterService.snapshotCount.load());
}

TEST_F(WorkerAppLifecycleTest, StopDuringStartingRequestsRollback)
{
    m_masterService.blockRegister = true;
    WorkerApp app(MakeOptions());
    std::atomic<bool> startResult{true};
    std::thread startThread([&]() { startResult.store(app.Start()); });
    m_masterService.WaitForRegisterEntry();
    std::thread stopThread([&app]() { app.Stop(); });

    const bool stopObserved =
        WaitUntil([&app]() { return app.GetState() == WorkerApp::State::kStopping; }, std::chrono::milliseconds(200));
    m_masterService.ReleaseRegister();
    startThread.join();
    stopThread.join();

    EXPECT_TRUE(stopObserved);
    EXPECT_FALSE(startResult.load());
    EXPECT_EQ(WorkerApp::State::kStopped, app.GetState());
    EXPECT_EQ(1, m_masterService.unregisterCount.load());
}

TEST_F(WorkerAppLifecycleTest, SessionRegistersConfiguredFixedEndpoint)
{
    const std::string endpoint = FreeWorkerEndpoint();
    WorkerApp app(MakeOptions(endpoint));
    ASSERT_TRUE(app.Start());

    EXPECT_EQ(endpoint, m_masterService.LastRegisterEndpoint());
    app.Stop();
    EXPECT_EQ(1, m_masterService.unregisterCount.load());
}

TEST_F(WorkerAppLifecycleTest, DynamicWorkerEndpointIsRejectedBeforeRegistration)
{
    WorkerApp app(MakeOptions("127.0.0.1:0"));
    EXPECT_FALSE(app.Start());
    EXPECT_EQ(WorkerApp::State::kFailed, app.GetState());
    EXPECT_EQ(0, m_masterService.registerCount.load());
}

TEST_F(WorkerAppLifecycleTest, WildcardWorkerEndpointIsRejectedBeforeRegistration)
{
    WorkerApp app(MakeOptions("0.0.0.0:8720"));
    EXPECT_FALSE(app.Start());
    EXPECT_EQ(WorkerApp::State::kFailed, app.GetState());
    EXPECT_EQ(0, m_masterService.registerCount.load());
}

TEST_F(WorkerAppLifecycleTest, DestructorAfterPartialStartIsSafe)
{
    m_masterService.registerCode = 1;
    {
        auto app = std::make_unique<WorkerApp>(MakeOptions());
        EXPECT_FALSE(app->Start());
    }
    SUCCEED();
}

}  // namespace
}  // namespace dcp
