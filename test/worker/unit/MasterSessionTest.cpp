/**
 * @file MasterSessionTest.cpp
 * @brief Worker 控制面会话测试
 */

#include <atomic>
#include <chrono>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

#include <brpc/closure_guard.h>
#include <brpc/server.h>
#include <gtest/gtest.h>

#include "Master/MasterSession.h"
#include "Plugin/PluginClient.h"
#include "Plugin/PluginDirectory.h"
#include "Plugin/PluginService.h"

namespace dcp {
namespace {

bool WaitUntil(const std::function<bool()>& predicate, std::chrono::milliseconds timeout = std::chrono::seconds(2))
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

class FakeMasterControl final : public dcp::master::v2::MasterControlService, public dcp::v1::MasterWorkerControlService
{
public:
    void RegisterWorker(google::protobuf::RpcController*, const dcp::master::v2::RegisterWorkerRequest* request,
                        dcp::master::v2::RegisterWorkerResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard doneGuard(done);
        std::lock_guard<std::mutex> lock(m_mutex);
        ++m_registerCalls;
        m_lastEndpoint = request->endpoint();
        m_lastInstanceId = request->instance_id();
        m_lastCapacity = request->capacity();
        response->set_success(m_acceptRegister);
        response->set_message(m_acceptRegister ? "ok" : "拒绝注册");
    }

    void WorkerHeartbeat(google::protobuf::RpcController*, const dcp::master::v2::WorkerHeartbeatRequest*,
                         dcp::master::v2::WorkerHeartbeatResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard doneGuard(done);
        std::lock_guard<std::mutex> lock(m_mutex);
        ++m_heartbeatCalls;
        response->set_registered(m_registered);
        m_registered = true;
    }

    void ReportPlugins(google::protobuf::RpcController*, const dcp::master::v2::ReportPluginsRequest* request,
                       dcp::master::v2::ReportPluginsResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard doneGuard(done);
        std::lock_guard<std::mutex> lock(m_mutex);
        ++m_pluginReportCalls;
        m_lastPluginCount = request->plugins_size();
        if (!request->plugins().empty()) {
            m_lastPluginName = request->plugins(0).name();
        }
        response->set_success(true);
        response->set_message("ok");
    }

    void ReportWorkerSnapshot(google::protobuf::RpcController*, const dcp::v1::ReportWorkerSnapshotRequest* request,
                              dcp::v1::ReportWorkerSnapshotResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard doneGuard(done);
        std::lock_guard<std::mutex> lock(m_mutex);
        ++m_snapshotCalls;
        response->mutable_status()->set_code(m_snapshotCode);
        response->mutable_status()->set_message("snapshot");
        response->set_master_epoch("epoch-a");
        response->set_accepted_revision(request->revision());
    }

    bool Start()
    {
        brpc::ServiceOptions options;
        options.ownership = brpc::SERVER_DOESNT_OWN_SERVICE;
        if (m_server.AddService(static_cast<dcp::master::v2::MasterControlService*>(this), options) != 0 ||
            m_server.AddService(static_cast<dcp::v1::MasterWorkerControlService*>(this), options) != 0) {
            return false;
        }
        return m_server.Start("127.0.0.1:0", nullptr) == 0;
    }

    void Stop()
    {
        m_server.Stop(0);
        m_server.Join();
    }

    std::string Address() const { return "127.0.0.1:" + std::to_string(m_server.listen_address().port); }

    int RegisterCalls() const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_registerCalls;
    }

    int PluginReportCalls() const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_pluginReportCalls;
    }

    int SnapshotCalls() const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_snapshotCalls;
    }

    int LastPluginCount() const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_lastPluginCount;
    }

    void LoseRegistration()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_registered = false;
    }

    bool m_acceptRegister = true;
    dcp::v1::OperationCode m_snapshotCode = dcp::v1::OPERATION_CODE_OK;

private:
    mutable std::mutex m_mutex;
    brpc::Server m_server;
    bool m_registered = true;
    int m_registerCalls = 0;
    int m_heartbeatCalls = 0;
    int m_pluginReportCalls = 0;
    int m_snapshotCalls = 0;
    int m_lastPluginCount = 0;
    std::string m_lastEndpoint;
    std::string m_lastInstanceId;
    std::string m_lastPluginName;
    std::uint32_t m_lastCapacity = 0;
};

class MasterSessionTest : public ::testing::Test
{
protected:
    void SetUp() override { ASSERT_TRUE(m_master.Start()); }
    void TearDown() override { m_master.Stop(); }

    MasterSessionOptions Options() const
    {
        MasterSessionOptions options;
        options.masterAddress = m_master.Address();
        options.workerEndpoint = "127.0.0.1:8720";
        options.workerInstanceId = "worker-instance";
        options.maxConcurrency = 4;
        options.snapshotInterval = std::chrono::milliseconds(20);
        options.rpcTimeoutMs = 200;
        return options;
    }

    void AddPlugin()
    {
        worker::RegisterPluginCommand command;
        command.descriptor.identity = {{PluginType::kModel, "acoustic", 12}, "Bellhop 声场模型"};
        command.instanceId = "plugin-instance";
        command.rpcEndpoint = "127.0.0.1:9200";
        command.descriptor.modelInfoJson = "{}";
        ASSERT_TRUE(m_directory.ReplaceVerified(command).IsSuccess());
    }

    FakeMasterControl m_master;
    PluginDirectory m_directory;
    PluginClient m_client;
    PluginService m_plugins{{}, m_directory, m_client};
};

TEST_F(MasterSessionTest, RegistersAndReportsEmptyProjection)
{
    MasterSession session(Options());
    ASSERT_TRUE(session.Start(m_plugins));
    ASSERT_TRUE(WaitUntil([this]() { return m_master.SnapshotCalls() > 0; }));

    EXPECT_EQ("worker-instance", session.InstanceId());
    EXPECT_GE(m_master.RegisterCalls(), 1);
    EXPECT_GE(m_master.PluginReportCalls(), 1);
    EXPECT_EQ(0, m_master.LastPluginCount());
    EXPECT_EQ("epoch-a", session.MasterEpoch());
    session.Stop();
}

TEST_F(MasterSessionTest, PluginChangeTriggersFullReport)
{
    MasterSession session(Options());
    ASSERT_TRUE(session.Start(m_plugins));
    ASSERT_TRUE(WaitUntil([this]() { return m_master.PluginReportCalls() > 0; }));
    AddPlugin();
    session.NotifyPluginsChanged();

    ASSERT_TRUE(WaitUntil([this]() { return m_master.LastPluginCount() == 1; }));
    session.Stop();
}

TEST_F(MasterSessionTest, LostHeartbeatRegistrationIsRecovered)
{
    MasterSession session(Options());
    ASSERT_TRUE(session.Start(m_plugins));
    const int initialCalls = m_master.RegisterCalls();
    m_master.LoseRegistration();

    ASSERT_TRUE(WaitUntil([this, initialCalls]() { return m_master.RegisterCalls() > initialCalls; }));
    session.Stop();
}

TEST_F(MasterSessionTest, PermanentLegacySnapshotRejectionCallsCallback)
{
    m_master.m_snapshotCode = dcp::v1::OPERATION_CODE_INVALID_ARGUMENT;
    std::atomic<bool> failed{false};
    auto options = Options();
    options.permanentFailureCallback = [&failed](const std::string&) { failed.store(true, std::memory_order_release); };
    MasterSession session(options);
    ASSERT_TRUE(session.Start(m_plugins));

    EXPECT_TRUE(WaitUntil([&failed]() { return failed.load(std::memory_order_acquire); }));
    session.Stop();
}

TEST_F(MasterSessionTest, RegistrationFailureAndStopAreDeterministic)
{
    m_master.m_acceptRegister = false;
    MasterSession session(Options());
    EXPECT_FALSE(session.Start(m_plugins));
    session.Stop();
    session.Stop();
}

}  // namespace
}  // namespace dcp
