/**
 * @file MasterSessionTest.cpp
 * @brief Worker 控制面会话测试
 */

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <future>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <brpc/channel.h>
#include <brpc/closure_guard.h>
#include <brpc/server.h>
#include <gtest/gtest.h>

#include "Identity/Uuid.h"
#include "node_control_v4.pb.h"
#include "rpc/node/MasterSession.h"
#include "rpc/plugin/PluginClient.h"
#include "runtime/execution/PluginDirectory.h"
#include "runtime/execution/PluginService.h"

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

class FakeMasterControl final : public dcp::node::v4::NodeControlService
{
public:
    void RegisterWorker(
        google::protobuf::RpcController*, const dcp::node::v4::RegisterWorkerRequest* request,
        dcp::node::v4::RegisterWorkerResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard doneGuard(done);
        std::unique_lock<std::mutex> lock(m_mutex);
        ++m_registerCalls;
        m_condition.notify_all();
        m_condition.wait(lock, [this] { return !m_blockRegister; });
        m_lastEndpoint = request->endpoint();
        m_lastInstanceId = request->instance_id();
        m_lastCapacity = request->capacity();
        response->set_protocol_version(m_responseVersion);
        response->set_success(m_acceptRegister);
        response->set_control_instance_id("11111111-1111-4111-8111-111111111111");
        response->set_message(m_acceptRegister ? "ok" : "拒绝注册");
    }

    void WorkerHeartbeat(
        google::protobuf::RpcController*, const dcp::node::v4::WorkerHeartbeatRequest*,
        dcp::node::v4::WorkerHeartbeatResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard doneGuard(done);
        std::lock_guard<std::mutex> lock(m_mutex);
        ++m_heartbeatCalls;
        response->set_protocol_version(m_responseVersion);
        response->set_registered(m_registered);
        m_registered = true;
    }

    void ReportPlugins(
        google::protobuf::RpcController*, const dcp::node::v4::ReportPluginsRequest* request,
        dcp::node::v4::ReportPluginsResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard doneGuard(done);
        std::function<void()> callback;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            ++m_pluginReportCalls;
            EXPECT_GT(request->report_sequence(), m_lastReportSequence);
            m_lastReportSequence = request->report_sequence();
            m_reportTimes.push_back(std::chrono::steady_clock::now());
            m_lastPluginCount = request->plugins_size();
            m_lastProfiles.assign(request->plugins().begin(), request->plugins().end());
            if (!request->plugins().empty()) {
                m_lastPluginName = request->plugins(0).plugin().definition().display_name();
            }
            response->set_protocol_version(m_responseVersion);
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
        if (m_server.AddService(static_cast<dcp::node::v4::NodeControlService*>(this), options) != 0) {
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

    void BlockRegister()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_blockRegister = true;
    }
    void ReleaseRegister()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_blockRegister = false;
        m_condition.notify_all();
    }
    void SetProtocolVersion(std::uint32_t version)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_responseVersion = version;
    }
    std::vector<common::v4::PluginInstanceAdvertisement> LastProfiles() const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_lastProfiles;
    }

    bool m_acceptRegister = true;

private:
    mutable std::mutex m_mutex;
    brpc::Server m_server;
    std::condition_variable m_condition;
    bool m_blockRegister = false;
    std::uint32_t m_responseVersion = 4;
    std::vector<common::v4::PluginInstanceAdvertisement> m_lastProfiles;
    bool m_registered = true;
    bool m_rejectReports = false;
    int m_registerCalls = 0;
    int m_heartbeatCalls = 0;
    int m_pluginReportCalls = 0;
    std::uint64_t m_lastReportSequence = 0;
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
        options.platformEndpoint = "127.0.0.1:8720";
        options.workerInstanceId = "11111111-1111-4111-8111-111111111111";
        options.maxConcurrency = 4;
        options.policy.heartbeatInterval = std::chrono::milliseconds(20);
        options.policy.rpcTimeoutMs = 200;
        return options;
    }

    void AddPlugin(
        std::size_t inputBytes = 1024, std::size_t resultBytes = 1024,
        const std::string& instanceId = "22222222-2222-4222-8222-222222222222",
        const std::string& endpoint = "127.0.0.1:9200"
    )
    {
        worker::RegisterPluginCommand command;
        command.descriptor.pluginId = "test.model";
        command.descriptor.displayName = "Bellhop 声场模型";
        command.descriptor.version = "1.0";
        command.descriptor.packageDigest.assign(64, 'a');
        command.descriptor.operations = {{"model.calculate", {"model.json", 1}, {"model.json", 1}}};
        command.instanceName = "模型实例";
        command.descriptor.limits.maxInputBytes = inputBytes;
        command.descriptor.limits.maxResultBytes = resultBytes;
        command.instanceId = instanceId;
        command.rpcEndpoint = endpoint;
        ASSERT_TRUE(m_directory.ReplaceVerified(command).IsSuccess());
    }

    FakeMasterControl m_master;
    PluginDirectory m_directory;
    PluginClient m_client;
    PluginService m_plugins{
        {},
        m_directory,
        [&](worker::PluginTarget target, execution_contract::ExecutionInvocation invocation, worker::TimePoint deadline,
            execution_contract::ExecutionDone done) {
            m_client.ExecuteAsync(std::move(target), std::move(invocation), deadline, std::move(done));
        }
    };
};

TEST_F(MasterSessionTest, RegistersAndReportsEmptyProjection)
{
    MasterSession session(Options());
    ASSERT_TRUE(session.Start(m_plugins));
    ASSERT_TRUE(WaitUntil([this]() { return m_master.PluginReportCalls() > 0; }));

    EXPECT_EQ("11111111-1111-4111-8111-111111111111", session.InstanceId());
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
    options.policy.heartbeatInterval = std::chrono::seconds(3);
    MasterSession session(options);
    ASSERT_TRUE(session.Start(m_plugins));
    ASSERT_TRUE(WaitUntil([&] { return m_master.PluginReportCalls() == 1; }));
    AddPlugin();
    session.NotifyPluginsChanged();
    EXPECT_TRUE(WaitUntil([&] { return m_master.LastPluginCount() == 1; }, std::chrono::milliseconds(300)));
    EXPECT_TRUE(m_directory
                    .Remove(
                        {"127.0.0.1:9200", "22222222-2222-4222-8222-222222222222"},
                        worker::PluginRemovalReason::kRuntimeReplaced
                    )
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
    options.policy.heartbeatInterval = std::chrono::seconds(3);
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
    options.policy.heartbeatInterval = std::chrono::milliseconds(100);
    MasterSession session(options);
    ASSERT_TRUE(session.Start(m_plugins));
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(350);
    do {
        AddPlugin();
        session.NotifyPluginsChanged();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        m_directory.Remove(
            {"127.0.0.1:9200", "22222222-2222-4222-8222-222222222222"}, worker::PluginRemovalReason::kRuntimeReplaced
        );
        session.NotifyPluginsChanged();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    } while (std::chrono::steady_clock::now() < deadline);
    EXPECT_GE(m_master.HeartbeatCalls(), 3);
    EXPECT_GT(m_master.PluginReportCalls(), 3);
}

TEST_F(MasterSessionTest, DirtyNotificationsCannotInterruptBackoffButStopCan)
{
    auto options = Options();
    options.policy.heartbeatInterval = std::chrono::milliseconds(50);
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
    options.policy.heartbeatInterval = std::chrono::milliseconds(50);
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

TEST_F(MasterSessionTest, ConcurrentStopWaitsForInitialRegistrationAndPreventsBackgroundStart)
{
    auto options = Options();
    options.policy.rpcTimeoutMs = 2000;
    MasterSession session(options);
    m_master.BlockRegister();
    auto start = std::async(std::launch::async, [&] { return session.Start(m_plugins); });
    const bool entered = WaitUntil([this] { return m_master.RegisterCalls() == 1; });
    auto stop = std::async(std::launch::async, [&] { session.Stop(); });
    const auto stoppedEarly = stop.wait_for(std::chrono::milliseconds(50));
    m_master.ReleaseRegister();
    EXPECT_TRUE(entered);
    EXPECT_EQ(stoppedEarly, std::future_status::timeout);
    EXPECT_FALSE(start.get());
    stop.get();
    EXPECT_EQ(m_master.PluginReportCalls(), 0);
    EXPECT_FALSE(session.Start(m_plugins));
}

TEST_F(MasterSessionTest, WrongProtocolResponseFailsAndCanRetryAfterRollback)
{
    MasterSession session(Options());
    m_master.SetProtocolVersion(2);
    EXPECT_FALSE(session.Start(m_plugins));
    m_master.SetProtocolVersion(4);
    EXPECT_TRUE(session.Start(m_plugins));
    EXPECT_TRUE(WaitUntil([this] { return m_master.PluginReportCalls() > 0; }));
    session.Stop();
}

TEST_F(MasterSessionTest, ReportsAllActualInstancesEvenWithIdenticalDescriptions)
{
    AddPlugin(16, 4096);
    AddPlugin(1024, 16, GenerateUuidV4(), "127.0.0.1:9201");
    AddPlugin(16, 4096, GenerateUuidV4(), "127.0.0.1:9202");
    MasterSession session(Options());
    ASSERT_TRUE(session.Start(m_plugins));
    ASSERT_TRUE(WaitUntil([this] { return m_master.LastPluginCount() == 3; }));
    const auto profiles = m_master.LastProfiles();
    ASSERT_EQ(profiles.size(), 3U);
    for (const auto& profile : profiles) {
        EXPECT_EQ(profile.plugin().definition().plugin_id(), "test.model");
        EXPECT_EQ(profile.plugin().definition().operations_size(), 1);
        EXPECT_TRUE(
            (profile.plugin().enabled_operations(0).max_input_bytes() == 16 &&
             profile.plugin().enabled_operations(0).max_result_bytes() == 4096) ||
            (profile.plugin().enabled_operations(0).max_input_bytes() == 1024 &&
             profile.plugin().enabled_operations(0).max_result_bytes() == 16)
        );
    }
    session.Stop();
}

TEST(MasterSessionOptionsTest, RejectsInvalidCapacityAndPolicyBeforeStart)
{
    MasterSessionOptions options;
    options.maxConcurrency = 0;
    EXPECT_THROW({ MasterSession session(options); }, std::invalid_argument);
    options = {};
    options.policy.heartbeatInterval = std::chrono::milliseconds(0);
    EXPECT_THROW({ MasterSession session(options); }, std::invalid_argument);
    options = {};
    options.policy.rpcTimeoutMs = -1;
    EXPECT_THROW({ MasterSession session(options); }, std::invalid_argument);
}

}  // namespace
}  // namespace dcp
