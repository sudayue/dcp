/**
 * @file MasterSessionTest.cpp
 * @brief Worker 控制面会话测试（C09.1-04 v2-only）
 */

#include <atomic>
#include <chrono>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <brpc/channel.h>
#include <brpc/closure_guard.h>
#include <brpc/server.h>
#include <gtest/gtest.h>

#include "Master/MasterSession.h"
#include "Plugin/PluginClient.h"
#include "Plugin/PluginDirectory.h"
#include "Plugin/PluginService.h"
#include "master_control_v2.pb.h"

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

class FakeMasterControl final : public dcp::master::v2::MasterControlService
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
        std::function<void()> callback;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            ++m_pluginReportCalls;
            m_reportTimes.push_back(std::chrono::steady_clock::now());
            m_lastPluginCount = request->plugins_size();
            if (!request->plugins().empty()) {
                m_lastPluginName = request->plugins(0).name();
            }
            response->set_success(!m_rejectReports);
            response->set_message(m_rejectReports ? "暂不可用" : "ok");
            callback = std::move(m_onReport);
        }
        if (callback) {
            callback();
        }
    }

    bool Start()
    {
        brpc::ServiceOptions options;
        options.ownership = brpc::SERVER_DOESNT_OWN_SERVICE;
        if (m_server.AddService(static_cast<dcp::master::v2::MasterControlService*>(this), options) != 0) {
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

    int LastPluginCount() const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_lastPluginCount;
    }

    std::string LastPluginName() const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_lastPluginName;
    }

    void LoseRegistration()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_registered = false;
    }

    void RejectReports(bool reject)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_rejectReports = reject;
    }

    int HeartbeatCalls() const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_heartbeatCalls;
    }

    std::vector<std::chrono::steady_clock::time_point> ReportTimes() const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_reportTimes;
    }

    void OnNextReport(std::function<void()> callback)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_onReport = std::move(callback);
    }

    bool m_acceptRegister = true;

private:
    mutable std::mutex m_mutex;
    brpc::Server m_server;
    bool m_registered = true;
    bool m_rejectReports = false;
    int m_registerCalls = 0;
    int m_heartbeatCalls = 0;
    int m_pluginReportCalls = 0;
    std::vector<std::chrono::steady_clock::time_point> m_reportTimes;
    std::function<void()> m_onReport;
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
        options.heartbeatInterval = std::chrono::milliseconds(20);
        options.rpcTimeoutMs = 200;
        return options;
    }

    void AddPlugin()
    {
        worker::RegisterPluginCommand command;
        command.identity = {{PluginType::kModel, "acoustic", 12}, "Bellhop 声场模型"};
        command.instanceId = "plugin-instance";
        command.rpcEndpoint = "127.0.0.1:9200";
        ASSERT_TRUE(m_directory.ReplaceVerified(command).IsSuccess());
    }

    FakeMasterControl m_master;
    PluginDirectory m_directory;
    PluginClient m_client;
    PluginService m_plugins{
        {}, m_directory, [&](worker::PluginTarget target, std::string payload, execution_contract::ExecutionDone done) {
            m_client.CalculateAsync(std::move(target), std::move(payload), std::move(done));
        }};
};

TEST_F(MasterSessionTest, RegistersAndReportsEmptyProjection)
{
    MasterSession session(Options());
    ASSERT_TRUE(session.Start(m_plugins));
    ASSERT_TRUE(WaitUntil([this]() { return m_master.PluginReportCalls() > 0; }));

    EXPECT_EQ("worker-instance", session.InstanceId());
    EXPECT_GE(m_master.RegisterCalls(), 1);
    EXPECT_GE(m_master.PluginReportCalls(), 1);
    EXPECT_EQ(0, m_master.LastPluginCount());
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
    EXPECT_EQ("Bellhop 声场模型", m_master.LastPluginName());
    session.Stop();
}

TEST_F(MasterSessionTest, AddAndRemoveAreReportedWellBeforeLongHeartbeatDeadline)
{
    auto options = Options();
    options.heartbeatInterval = std::chrono::seconds(3);
    MasterSession session(options);
    ASSERT_TRUE(session.Start(m_plugins));
    ASSERT_TRUE(WaitUntil([&] { return m_master.PluginReportCalls() == 1; }));
    AddPlugin();
    session.NotifyPluginsChanged();
    EXPECT_TRUE(WaitUntil([&] { return m_master.LastPluginCount() == 1; }, std::chrono::milliseconds(300)));
    EXPECT_TRUE(m_directory.Remove({"127.0.0.1:9200", "plugin-instance"}, worker::PluginRemovalReason::kRuntimeReplaced)
                    .has_value());
    session.NotifyPluginsChanged();
    EXPECT_TRUE(WaitUntil([&] { return m_master.LastPluginCount() == 0; }, std::chrono::milliseconds(300)));
    const auto start = std::chrono::steady_clock::now();
    session.Stop();
    EXPECT_LT(std::chrono::steady_clock::now() - start, std::chrono::milliseconds(200));
}

TEST_F(MasterSessionTest, ChangeDuringReportIsNotLost)
{
    auto options = Options();
    options.heartbeatInterval = std::chrono::seconds(3);
    MasterSession session(options);
    m_master.OnNextReport([&] {
        AddPlugin();
        session.NotifyPluginsChanged();
    });
    ASSERT_TRUE(session.Start(m_plugins));
    EXPECT_TRUE(WaitUntil([&] { return m_master.LastPluginCount() == 1; }, std::chrono::milliseconds(300)));
    EXPECT_EQ(2, m_master.PluginReportCalls());
}

TEST_F(MasterSessionTest, ContinuousChangesDoNotPostponeHeartbeats)
{
    auto options = Options();
    options.heartbeatInterval = std::chrono::milliseconds(100);
    MasterSession session(options);
    ASSERT_TRUE(session.Start(m_plugins));
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(350);
    do {
        AddPlugin();
        session.NotifyPluginsChanged();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        m_directory.Remove({"127.0.0.1:9200", "plugin-instance"}, worker::PluginRemovalReason::kRuntimeReplaced);
        session.NotifyPluginsChanged();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    } while (std::chrono::steady_clock::now() < deadline);
    EXPECT_GE(m_master.HeartbeatCalls(), 3);
    EXPECT_GT(m_master.PluginReportCalls(), 3);
}

TEST_F(MasterSessionTest, DirtyNotificationsCannotInterruptBackoffButStopCan)
{
    auto options = Options();
    options.heartbeatInterval = std::chrono::milliseconds(50);
    m_master.RejectReports(true);
    MasterSession session(options);
    ASSERT_TRUE(session.Start(m_plugins));
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(250);
    do {
        session.NotifyPluginsChanged();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    } while (std::chrono::steady_clock::now() < deadline);
    const auto times = m_master.ReportTimes();
    ASSERT_GE(times.size(), 3U);
    EXPECT_LE(times.size(), 4U);
    EXPECT_GE(times[1] - times[0], std::chrono::milliseconds(45));
    EXPECT_GE(times[2] - times[1], std::chrono::milliseconds(95));
    const auto start = std::chrono::steady_clock::now();
    session.Stop();
    EXPECT_LT(std::chrono::steady_clock::now() - start, std::chrono::milliseconds(100));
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

TEST_F(MasterSessionTest, ReportPluginsRejectionRetriesWithBackoff)
{
    m_master.RejectReports(true);
    MasterSession session(Options());
    ASSERT_TRUE(session.Start(m_plugins));
    ASSERT_TRUE(WaitUntil([this]() { return m_master.PluginReportCalls() > 2; }));

    m_master.RejectReports(false);
    AddPlugin();
    session.NotifyPluginsChanged();
    ASSERT_TRUE(WaitUntil([this]() { return m_master.LastPluginCount() == 1; }));
    EXPECT_EQ("Bellhop 声场模型", m_master.LastPluginName());
    session.Stop();
}

TEST_F(MasterSessionTest, SustainedRejectionDoesNotStormMaster)
{
    // 退避失效时循环以 RPC 往返频率重试（数百次/窗口），退避生效时约 3~4 次
    MasterSessionOptions options = Options();
    options.heartbeatInterval = std::chrono::milliseconds(50);
    m_master.RejectReports(true);
    MasterSession session(options);
    ASSERT_TRUE(session.Start(m_plugins));
    std::this_thread::sleep_for(std::chrono::milliseconds(400));
    const int reportCalls = m_master.PluginReportCalls();
    session.Stop();

    EXPECT_GE(reportCalls, 2);
    EXPECT_LE(reportCalls, 10);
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
