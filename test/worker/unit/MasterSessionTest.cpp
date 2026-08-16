/**
 * @file MasterSessionTest.cpp
 * @brief MasterSession 统一控制面会话单元测试
 *
 * 以真实 brpc Server 承载 FakeMaster 控制服务，配合真实 PluginService/TaskService
 * （不启动后台线程）验证：注册/注销、周期快照与恢复注册、永久失败回调、
 * 事件异步投递/合并/停机刷新与丢弃语义。
 */

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <brpc/closure_guard.h>
#include <brpc/server.h>
#include <gtest/gtest.h>

#include "Master/MasterSession.h"
#include "Plugin/PluginClient.h"
#include "Plugin/PluginDirectory.h"
#include "Plugin/PluginService.h"
#include "Task/TaskService.h"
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

/**
 * @brief 可编程的 Master 控制面伪服务
 *
 * 记录调用顺序与各 RPC 计数，支持按 Job 阻塞事件 RPC、按序号返回快照错误码。
 */
class FakeMaster final : public dcp::v1::MasterWorkerControlService, public dcp::master::v2::MasterControlService
{
public:
    void RegisterWorker(google::protobuf::RpcController*, const dcp::master::v2::RegisterWorkerRequest* request,
                        dcp::master::v2::RegisterWorkerResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard doneGuard(done);
        std::lock_guard<std::mutex> lock(m_mutex);
        m_sequence.push_back("register");
        ++registerCount;
        lastRegisterInstance = request->instance_id();
        response->set_success(registerCode == 0);
        response->set_message(registerCode == 0 ? "ok" : "注册失败");
    }

    void WorkerHeartbeat(google::protobuf::RpcController*, const dcp::master::v2::WorkerHeartbeatRequest*,
                         dcp::master::v2::WorkerHeartbeatResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard doneGuard(done);
        ++heartbeatCount;
        const int remainingFailures = heartbeatUnregisteredResponses.load();
        if (remainingFailures > 0) {
            heartbeatUnregisteredResponses.fetch_sub(1);
            response->set_registered(false);
            return;
        }
        response->set_registered(true);
    }

    void ReportPlugins(google::protobuf::RpcController*, const dcp::master::v2::ReportPluginsRequest* request,
                       dcp::master::v2::ReportPluginsResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard doneGuard(done);
        bool reportSucceeded = true;
        {
            std::unique_lock<std::mutex> lock(pluginReportMutex);
            ++pluginReportCount;
            ++pluginReportsInFlight;
            maxPluginReportsInFlight = std::max(maxPluginReportsInFlight, pluginReportsInFlight);
            pluginReportEntered = true;
            pluginReportCondition.notify_all();
            pluginReportCondition.wait(lock, [this]() { return !blockPluginReport || allowPluginReportToReturn; });
            if (pluginReportFailuresRemaining > 0) {
                --pluginReportFailuresRemaining;
                reportSucceeded = false;
            }
            --pluginReportsInFlight;
        }
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            lastPluginReport = *request;
        }
        response->set_success(reportSucceeded);
        response->set_message(reportSucceeded ? "ok" : "注入的 Plugin 报告失败");
    }

    void RegisterWorker(google::protobuf::RpcController*, const dcp::v1::RegisterWorkerRequest* request,
                        dcp::v1::RegisterWorkerResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard doneGuard(done);
        std::lock_guard<std::mutex> lock(m_mutex);
        m_sequence.push_back("register");
        ++registerCount;
        lastOnlyIfAbsent = request->only_if_absent();
        lastRegisterInstance = request->worker_instance_id();
        response->set_code(registerCode);
        response->set_message(registerCode == 0 ? "ok" : "注册失败");
        response->set_master_epoch(registerEpoch);
        response->set_disposition(registerCode == 0 ? dcp::v1::REGISTER_WORKER_DISPOSITION_ACCEPTED
                                                    : dcp::v1::REGISTER_WORKER_DISPOSITION_UNSPECIFIED);
    }

    void UnregisterWorker(google::protobuf::RpcController*, const dcp::v1::UnregisterWorkerRequest*,
                          dcp::v1::UnregisterWorkerResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard doneGuard(done);
        std::lock_guard<std::mutex> lock(m_mutex);
        m_sequence.push_back("unregister");
        ++unregisterCount;
        response->set_code(0);
        response->set_message("ok");
    }

    void ReportWorkerSnapshot(google::protobuf::RpcController*, const dcp::v1::ReportWorkerSnapshotRequest* request,
                              dcp::v1::ReportWorkerSnapshotResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard doneGuard(done);
        dcp::v1::OperationCode code = dcp::v1::OPERATION_CODE_OK;
        {
            std::unique_lock<std::mutex> lock(m_mutex);
            ++snapshotCount;
            m_sequence.push_back("snapshot");
            lastSnapshotRevision = request->revision();
            lastSnapshotEndpoint = request->endpoint();
            lastSnapshotInstance = request->worker_instance_id();
            if (snapshotCount == 1) {
                code = firstSnapshotCode;
            }
            snapshotEntered = true;
            snapshotCondition.notify_all();
            if (blockSnapshot) {
                snapshotCondition.wait(lock, [this]() { return allowSnapshotToReturn; });
            }
        }
        response->mutable_status()->set_code(code);
        response->mutable_status()->set_message(code == dcp::v1::OPERATION_CODE_OK ? "ok" : "快照拒绝");
        response->set_master_epoch(snapshotEpoch);
        response->set_accepted_revision(request->revision());
    }

    void ReportJobEvent(google::protobuf::RpcController*, const dcp::v1::ReportJobEventRequest* request,
                        dcp::v1::ReportJobEventResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard doneGuard(done);
        std::unique_lock<std::mutex> lock(m_mutex);
        m_sequence.push_back("event:" + request->job_id());
        ++eventAttempts[request->job_id()];
        recordedEvents.push_back(*request);
        if (!blockJobId.empty() && request->job_id() == blockJobId) {
            eventEntered = true;
            eventCondition.notify_all();
            eventCondition.wait(lock, [this]() { return allowEventsToReturn; });
        }
        // 临时传输失败注入：前 failEventTimes 次事件 RPC 返回 UNAVAILABLE
        if (failEventTimes > 0) {
            --failEventTimes;
            response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_UNAVAILABLE);
            response->mutable_status()->set_message("注入的临时传输失败");
            return;
        }
        if (nextEventCode != dcp::v1::OPERATION_CODE_OK) {
            response->mutable_status()->set_code(nextEventCode);
            response->mutable_status()->set_message("注入的确定事件失败");
            nextEventCode = dcp::v1::OPERATION_CODE_OK;
            return;
        }
        ++eventCount;
        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_OK);
        response->set_accepted_revision(request->event_revision());
    }

    int EventAttempts(const std::string& jobId)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        const auto found = eventAttempts.find(jobId);
        return found == eventAttempts.end() ? 0 : found->second;
    }

    void WaitForSnapshotEntry()
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        snapshotCondition.wait(lock, [this]() { return snapshotEntered; });
    }

    void ReleaseSnapshot()
    {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            allowSnapshotToReturn = true;
        }
        snapshotCondition.notify_all();
    }

    void WaitForEventEntry()
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        eventCondition.wait(lock, [this]() { return eventEntered; });
    }

    void ReleaseEvents()
    {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            allowEventsToReturn = true;
        }
        eventCondition.notify_all();
    }

    void WaitForPluginReportEntry()
    {
        std::unique_lock<std::mutex> lock(pluginReportMutex);
        pluginReportCondition.wait(lock, [this]() { return pluginReportEntered; });
    }

    void ReleasePluginReport()
    {
        {
            std::lock_guard<std::mutex> lock(pluginReportMutex);
            allowPluginReportToReturn = true;
        }
        pluginReportCondition.notify_all();
    }

    int MaxPluginReportsInFlight()
    {
        std::lock_guard<std::mutex> lock(pluginReportMutex);
        return maxPluginReportsInFlight;
    }

    dcp::master::v2::ReportPluginsRequest LastPluginReport()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return lastPluginReport;
    }

    std::vector<std::string> Sequence()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_sequence;
    }

    std::vector<dcp::v1::ReportJobEventRequest> RecordedEvents()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return recordedEvents;
    }

    int SnapshotCount()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return snapshotCount;
    }

    std::mutex m_mutex;
    std::condition_variable snapshotCondition;
    std::condition_variable eventCondition;
    std::mutex pluginReportMutex;
    std::condition_variable pluginReportCondition;
    std::atomic<int> registerCount{0};
    std::atomic<int> unregisterCount{0};
    std::atomic<int> eventCount{0};
    std::atomic<int> heartbeatCount{0};
    std::atomic<int> heartbeatUnregisteredResponses{0};
    std::atomic<int> pluginReportCount{0};
    int snapshotCount = 0;
    int registerCode = 0;
    std::string registerEpoch = "epoch-register";
    std::string snapshotEpoch = "epoch-snapshot";
    dcp::v1::OperationCode firstSnapshotCode = dcp::v1::OPERATION_CODE_OK;
    bool lastOnlyIfAbsent = false;
    std::string lastRegisterInstance;
    std::uint64_t lastSnapshotRevision = 0;
    std::string lastSnapshotEndpoint;
    std::string lastSnapshotInstance;
    bool blockSnapshot = false;
    bool allowSnapshotToReturn = false;
    bool snapshotEntered = false;
    dcp::master::v2::ReportPluginsRequest lastPluginReport;
    bool blockPluginReport = false;
    bool allowPluginReportToReturn = false;
    bool pluginReportEntered = false;
    int pluginReportsInFlight = 0;
    int maxPluginReportsInFlight = 0;
    int pluginReportFailuresRemaining = 0;
    std::string blockJobId;
    bool allowEventsToReturn = false;
    bool eventEntered = false;
    int failEventTimes = 0;                                             ///< 前 N 次事件 RPC 注入 UNAVAILABLE 临时失败
    dcp::v1::OperationCode nextEventCode = dcp::v1::OPERATION_CODE_OK;  ///< 下一次事件 RPC 的确定失败码

private:
    std::vector<std::string> m_sequence;
    std::vector<dcp::v1::ReportJobEventRequest> recordedEvents;
    std::unordered_map<std::string, int> eventAttempts;  ///< 逐 Job 事件 RPC 尝试次数（含失败）
};

class MasterSessionTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        ASSERT_EQ(0, m_masterServer.AddService(static_cast<dcp::v1::MasterWorkerControlService*>(&m_master),
                                               brpc::SERVER_DOESNT_OWN_SERVICE));
        ASSERT_EQ(0, m_masterServer.AddService(static_cast<dcp::master::v2::MasterControlService*>(&m_master),
                                               brpc::SERVER_DOESNT_OWN_SERVICE));
        brpc::ServerOptions options;
        options.idle_timeout_sec = -1;
        ASSERT_EQ(0, m_masterServer.Start("127.0.0.1:0", &options));
    }

    void TearDown() override
    {
        m_master.ReleaseSnapshot();
        m_master.ReleaseEvents();
        m_master.ReleasePluginReport();
        m_masterServer.Stop(0);
        m_masterServer.Join();
    }

    MasterSessionOptions MakeOptions() const
    {
        MasterSessionOptions options;
        options.masterAddress = "127.0.0.1:" + std::to_string(m_masterServer.listen_address().port);
        options.workerEndpoint = "127.0.0.1:18720";
        options.snapshotInterval = std::chrono::milliseconds(50);
        options.eventFlushDeadline = std::chrono::milliseconds(2000);
        options.eventRetryInterval = std::chrono::milliseconds(20);
        options.rpcTimeoutMs = 1000;
        return options;
    }

    FakeMaster m_master;
    brpc::Server m_masterServer;
    PluginDirectory m_directory{PluginDirectoryOptions{}};
    PluginClient m_client{PluginClientOptions{}};
    PluginService m_plugins{PluginServiceOptions{}, m_directory, m_client};
    TaskService m_tasks{TaskServiceOptions{}, m_plugins};
};

TEST_F(MasterSessionTest, InstanceIdIsStableAndUnique)
{
    MasterSession sessionA(MakeOptions());
    MasterSession sessionB(MakeOptions());

    EXPECT_FALSE(sessionA.InstanceId().empty());
    EXPECT_FALSE(sessionB.InstanceId().empty());
    EXPECT_NE(sessionA.InstanceId(), sessionB.InstanceId());
    EXPECT_EQ(sessionA.InstanceId(), sessionA.InstanceId());
}

TEST_F(MasterSessionTest, StartRegistersAndStopUnregisters)
{
    MasterSession session(MakeOptions());
    ASSERT_TRUE(session.Start(m_plugins, m_tasks));

    EXPECT_EQ(1, m_master.registerCount.load());
    EXPECT_TRUE(WaitUntil([this]() { return m_master.SnapshotCount() >= 1; }, std::chrono::milliseconds(2000)));
    EXPECT_TRUE(
        WaitUntil([&session]() { return session.MasterEpoch() == "epoch-snapshot"; }, std::chrono::milliseconds(2000)));
    EXPECT_EQ(session.InstanceId(), m_master.lastSnapshotInstance);
    EXPECT_EQ("127.0.0.1:18720", m_master.lastSnapshotEndpoint);

    session.Stop();
    EXPECT_EQ(1, m_master.unregisterCount.load());

    // 幂等停机
    session.Stop();
    EXPECT_EQ(1, m_master.unregisterCount.load());
}

TEST_F(MasterSessionTest, StartFailsWhenMasterRejectsRegistration)
{
    m_master.registerCode = 7;
    MasterSession session(MakeOptions());

    EXPECT_FALSE(session.Start(m_plugins, m_tasks));
    EXPECT_EQ(1, m_master.registerCount.load());
    EXPECT_EQ(0, m_master.unregisterCount.load());

    // 启动失败后 Stop 为空操作
    session.Stop();
    EXPECT_EQ(0, m_master.unregisterCount.load());
}

TEST_F(MasterSessionTest, StartFailsWhenMasterUnreachable)
{
    MasterSessionOptions options = MakeOptions();
    options.masterAddress = "127.0.0.1:1";  // 拒绝连接
    options.rpcTimeoutMs = 200;
    MasterSession session(options);

    EXPECT_FALSE(session.Start(m_plugins, m_tasks));
    EXPECT_EQ(0, m_master.registerCount.load());
}

TEST_F(MasterSessionTest, SnapshotRepeatsPeriodicallyWithMonotonicRevision)
{
    MasterSession session(MakeOptions());
    ASSERT_TRUE(session.Start(m_plugins, m_tasks));

    ASSERT_TRUE(WaitUntil([this]() { return m_master.SnapshotCount() >= 3; }, std::chrono::milliseconds(3000)));
    EXPECT_GE(m_master.lastSnapshotRevision, 1U);
    EXPECT_EQ("epoch-snapshot", session.MasterEpoch());

    session.Stop();
}

TEST_F(MasterSessionTest, PluginReportCoalescesDirtyChangesWithSingleRpcInFlight)
{
    m_master.blockPluginReport = true;
    MasterSession session(MakeOptions());
    ASSERT_TRUE(session.Start(m_plugins, m_tasks));
    m_master.WaitForPluginReportEntry();

    worker::RegisterPluginCommand command;
    command.descriptor.identity = {{PluginType::kModel, "acoustic", 12}, "Bellhop 声场模型"};
    command.instanceId = "plugin-instance-a";
    command.rpcEndpoint = "127.0.0.1:19002";
    ASSERT_TRUE(m_plugins.ReplaceVerified(command).IsSuccess());
    session.NotifyPluginsChanged();

    EXPECT_EQ(1, m_master.pluginReportCount.load());
    EXPECT_EQ(1, m_master.MaxPluginReportsInFlight());
    m_master.ReleasePluginReport();

    ASSERT_TRUE(
        WaitUntil([this]() { return m_master.pluginReportCount.load() >= 2; }, std::chrono::milliseconds(3000)));
    EXPECT_EQ(1, m_master.MaxPluginReportsInFlight());
    const auto report = m_master.LastPluginReport();
    ASSERT_EQ(1, report.plugins_size());
    EXPECT_EQ("Bellhop 声场模型", report.plugins(0).name());
    session.Stop();
}

TEST_F(MasterSessionTest, PluginReportFailureKeepsDirtyAndRetriesLatestSet)
{
    m_master.pluginReportFailuresRemaining = 1;
    MasterSession session(MakeOptions());
    ASSERT_TRUE(session.Start(m_plugins, m_tasks));

    ASSERT_TRUE(
        WaitUntil([this]() { return m_master.pluginReportCount.load() >= 2; }, std::chrono::milliseconds(3000)));
    EXPECT_EQ(1, m_master.MaxPluginReportsInFlight());
    session.Stop();
}

TEST_F(MasterSessionTest, UnregisteredHeartbeatRecoversThroughV2Register)
{
    MasterSession session(MakeOptions());
    ASSERT_TRUE(session.Start(m_plugins, m_tasks));
    ASSERT_TRUE(
        WaitUntil([this]() { return m_master.pluginReportCount.load() >= 1; }, std::chrono::milliseconds(3000)));

    m_master.heartbeatUnregisteredResponses.store(1);
    session.NotifySnapshot();

    ASSERT_TRUE(WaitUntil([this]() { return m_master.registerCount.load() >= 2; }, std::chrono::milliseconds(3000)));
    ASSERT_TRUE(
        WaitUntil([this]() { return m_master.pluginReportCount.load() >= 2; }, std::chrono::milliseconds(3000)));
    EXPECT_GE(m_master.heartbeatCount.load(), 1);
    session.Stop();
}

TEST_F(MasterSessionTest, SnapshotNotFoundTriggersConditionalReRegistration)
{
    m_master.firstSnapshotCode = dcp::v1::OPERATION_CODE_NOT_FOUND;
    MasterSession session(MakeOptions());
    ASSERT_TRUE(session.Start(m_plugins, m_tasks));

    // 首次 legacy 快照 NOT_FOUND → v2 Probe 注册恢复 → 重放快照成功
    ASSERT_TRUE(WaitUntil(
        [this]() {
            std::lock_guard<std::mutex> lock(m_master.m_mutex);
            return m_master.registerCount.load() >= 2 && m_master.snapshotCount >= 2;
        },
        std::chrono::milliseconds(3000)));
    EXPECT_EQ(session.InstanceId(), m_master.lastRegisterInstance);

    session.Stop();
    EXPECT_EQ(1, m_master.unregisterCount.load());
}

TEST_F(MasterSessionTest, PermanentSnapshotRejectionInvokesCallback)
{
    m_master.firstSnapshotCode = dcp::v1::OPERATION_CODE_INVALID_ARGUMENT;

    std::mutex failureMutex;
    std::condition_variable failureCondition;
    std::string failureMessage;
    MasterSessionOptions options = MakeOptions();
    options.permanentFailureCallback = [&](const std::string& message) {
        {
            std::lock_guard<std::mutex> lock(failureMutex);
            failureMessage = message;
        }
        failureCondition.notify_all();
    };
    MasterSession session(options);
    ASSERT_TRUE(session.Start(m_plugins, m_tasks));

    std::unique_lock<std::mutex> lock(failureMutex);
    ASSERT_TRUE(failureCondition.wait_for(lock, std::chrono::seconds(3), [&]() { return !failureMessage.empty(); }));
    EXPECT_EQ("快照拒绝", failureMessage);

    // 快照线程已自行退出，Stop 仍应干净完成
    lock.unlock();
    session.Stop();
    EXPECT_EQ(1, m_master.unregisterCount.load());
}

TEST_F(MasterSessionTest, PermanentFailureCallbackExceptionDoesNotKillSession)
{
    m_master.firstSnapshotCode = dcp::v1::OPERATION_CODE_INVALID_ARGUMENT;

    std::atomic<int> callbackCount{0};
    MasterSessionOptions options = MakeOptions();
    options.permanentFailureCallback = [&callbackCount](const std::string&) {
        callbackCount.fetch_add(1);
        throw std::runtime_error("permanent failure callback boom");
    };
    MasterSession session(options);
    ASSERT_TRUE(session.Start(m_plugins, m_tasks));

    // 回调抛异常不得终止会话：快照线程自行退出后 Stop 仍能完成注销
    ASSERT_TRUE(WaitUntil([&callbackCount]() { return callbackCount.load() >= 1; }, std::chrono::milliseconds(3000)));
    session.Stop();
    EXPECT_EQ(1, m_master.unregisterCount.load());
}

TEST_F(MasterSessionTest, StopFlushLoopRepeatedlyStable)
{
    constexpr int kRounds = 100;
    for (int round = 0; round < kRounds; ++round) {
        MasterSessionOptions options = MakeOptions();
        options.eventFlushDeadline = std::chrono::milliseconds(1000);
        MasterSession session(options);
        ASSERT_TRUE(session.Start(m_plugins, m_tasks));

        WorkerTaskEvent terminal;
        terminal.jobId = "flush-job-" + std::to_string(round);
        terminal.state = TaskExecutionState::kFailed;
        terminal.errorMessage = "Worker stopping";
        terminal.eventRevision = 1;
        session.Publish(terminal);
        session.Stop();
    }

    // 每轮一次注册/注销，全部终态事件均完成投递
    EXPECT_EQ(kRounds, m_master.registerCount.load());
    EXPECT_EQ(kRounds, m_master.unregisterCount.load());
    EXPECT_EQ(kRounds, m_master.eventCount.load());
}

TEST_F(MasterSessionTest, PublishNeverBlocksOnSlowMaster)
{
    m_master.blockJobId = "slow-job";
    MasterSession session(MakeOptions());
    ASSERT_TRUE(session.Start(m_plugins, m_tasks));

    WorkerTaskEvent slowEvent;
    slowEvent.jobId = "slow-job";
    slowEvent.state = TaskExecutionState::kRunning;
    slowEvent.eventRevision = 1;
    session.Publish(slowEvent);
    m_master.WaitForEventEntry();

    // 事件线程阻塞在 slow-job 的 RPC 上；其余 Publish 必须立即返回
    const auto publishStartedAt = std::chrono::steady_clock::now();
    for (int index = 0; index < 16; ++index) {
        WorkerTaskEvent event;
        event.jobId = "job-" + std::to_string(index);
        event.state = TaskExecutionState::kRunning;
        event.eventRevision = 1;
        session.Publish(event);
    }
    const auto publishElapsed = std::chrono::steady_clock::now() - publishStartedAt;
    EXPECT_LT(publishElapsed, std::chrono::milliseconds(100));

    m_master.ReleaseEvents();
    ASSERT_TRUE(WaitUntil([this]() { return m_master.eventCount.load() >= 17; }, std::chrono::milliseconds(3000)));
    session.Stop();
}

TEST_F(MasterSessionTest, PublishCoalescesSameJobKeepingLatestRevision)
{
    m_master.blockJobId = "blocker";
    MasterSession session(MakeOptions());
    ASSERT_TRUE(session.Start(m_plugins, m_tasks));

    WorkerTaskEvent blocker;
    blocker.jobId = "blocker";
    blocker.state = TaskExecutionState::kRunning;
    blocker.eventRevision = 1;
    session.Publish(blocker);
    m_master.WaitForEventEntry();

    // 事件线程被 blocker 占用，coalesce-job 的两次事件在队列内合并
    WorkerTaskEvent stale;
    stale.jobId = "coalesce-job";
    stale.state = TaskExecutionState::kRunning;
    stale.progressPercent = 10;
    stale.eventRevision = 1;
    session.Publish(stale);

    WorkerTaskEvent terminal;
    terminal.jobId = "coalesce-job";
    terminal.state = TaskExecutionState::kSucceeded;
    terminal.progressPercent = 100;
    terminal.eventRevision = 2;
    session.Publish(terminal);

    m_master.ReleaseEvents();
    ASSERT_TRUE(WaitUntil([this]() { return m_master.eventCount.load() >= 2; }, std::chrono::milliseconds(3000)));
    session.Stop();

    const auto events = m_master.RecordedEvents();
    int coalescedDeliveries = 0;
    for (const auto& event : events) {
        if (event.job_id() == "coalesce-job") {
            ++coalescedDeliveries;
            EXPECT_EQ(2U, event.event_revision());
            EXPECT_EQ(dcp::v1::JOB_STATE_SUCCEEDED, event.state());
            EXPECT_EQ(100U, event.progress_percent());
        }
    }
    EXPECT_EQ(1, coalescedDeliveries);
}

TEST_F(MasterSessionTest, StopFlushesQueuedEventsBeforeUnregister)
{
    m_master.blockJobId = "blocker";
    MasterSessionOptions options = MakeOptions();
    options.eventFlushDeadline = std::chrono::milliseconds(3000);
    MasterSession session(options);
    ASSERT_TRUE(session.Start(m_plugins, m_tasks));

    WorkerTaskEvent blocker;
    blocker.jobId = "blocker";
    blocker.state = TaskExecutionState::kRunning;
    blocker.eventRevision = 1;
    session.Publish(blocker);
    m_master.WaitForEventEntry();

    WorkerTaskEvent terminal;
    terminal.jobId = "flush-job";
    terminal.state = TaskExecutionState::kFailed;
    terminal.errorMessage = "执行失败";
    terminal.eventRevision = 5;
    session.Publish(terminal);

    std::thread stopThread([&session]() { session.Stop(); });
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    EXPECT_EQ(0, m_master.unregisterCount.load());
    m_master.ReleaseEvents();
    stopThread.join();

    EXPECT_EQ(1, m_master.unregisterCount.load());
    EXPECT_EQ(2, m_master.eventCount.load());
    const auto sequence = m_master.Sequence();
    const auto flushPosition = std::find(sequence.begin(), sequence.end(), "event:flush-job");
    const auto unregisterPosition = std::find(sequence.begin(), sequence.end(), "unregister");
    ASSERT_NE(sequence.end(), flushPosition);
    ASSERT_NE(sequence.end(), unregisterPosition);
    EXPECT_LT(flushPosition, unregisterPosition);
}

TEST_F(MasterSessionTest, StopHonorsFlushDeadlineUnderBlockedMaster)
{
    m_master.blockJobId = "stuck-job";
    MasterSessionOptions options = MakeOptions();
    options.eventFlushDeadline = std::chrono::milliseconds(100);
    options.rpcTimeoutMs = 300;
    MasterSession session(options);
    ASSERT_TRUE(session.Start(m_plugins, m_tasks));

    WorkerTaskEvent stuckEvent;
    stuckEvent.jobId = "stuck-job";
    stuckEvent.state = TaskExecutionState::kRunning;
    stuckEvent.eventRevision = 1;
    session.Publish(stuckEvent);
    m_master.WaitForEventEntry();

    const auto stopStartedAt = std::chrono::steady_clock::now();
    session.Stop();
    const auto stopElapsed = std::chrono::steady_clock::now() - stopStartedAt;

    // 刷新预算 + 在途 RPC 超时后必须放弃刷新并完成注销
    EXPECT_LT(stopElapsed, std::chrono::milliseconds(2000));
    EXPECT_EQ(1, m_master.unregisterCount.load());
    m_master.ReleaseEvents();
}

TEST_F(MasterSessionTest, StopFlushRetriesTransientFailurePreservingOrder)
{
    m_master.blockJobId = "job-a";
    m_master.failEventTimes = 2;
    MasterSessionOptions options = MakeOptions();
    options.eventFlushDeadline = std::chrono::milliseconds(3000);
    options.eventRetryInterval = std::chrono::milliseconds(20);
    options.maxEventRetries = 3;
    MasterSession session(options);
    ASSERT_TRUE(session.Start(m_plugins, m_tasks));

    WorkerTaskEvent eventA;
    eventA.jobId = "job-a";
    eventA.state = TaskExecutionState::kFailed;
    eventA.errorMessage = "Worker stopping";
    eventA.eventRevision = 1;
    session.Publish(eventA);
    m_master.WaitForEventEntry();

    WorkerTaskEvent eventB;
    eventB.jobId = "job-b";
    eventB.state = TaskExecutionState::kFailed;
    eventB.errorMessage = "Worker stopping";
    eventB.eventRevision = 1;
    session.Publish(eventB);

    // 停机刷新期间前两次事件 RPC 注入临时失败：必须有限重试且保持顺序
    std::thread stopThread([&session]() { session.Stop(); });
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    m_master.ReleaseEvents();
    stopThread.join();

    EXPECT_EQ(1, m_master.unregisterCount.load());
    EXPECT_EQ(2, m_master.eventCount.load());
    EXPECT_EQ(3, m_master.EventAttempts("job-a"));  // 2 次注入失败 + 1 次成功
    EXPECT_EQ(1, m_master.EventAttempts("job-b"));

    const auto sequence = m_master.Sequence();
    const auto lastARev = std::find(sequence.rbegin(), sequence.rend(), "event:job-a");
    const auto firstB = std::find(sequence.begin(), sequence.end(), "event:job-b");
    const auto unregisterPosition = std::find(sequence.begin(), sequence.end(), "unregister");
    ASSERT_NE(sequence.rend(), lastARev);
    ASSERT_NE(sequence.end(), firstB);
    ASSERT_NE(sequence.end(), unregisterPosition);
    const auto lastA = std::prev(lastARev.base());
    EXPECT_LT(lastA, firstB);
    EXPECT_LT(firstB, unregisterPosition);
}

TEST_F(MasterSessionTest, StopFlushDropsTerminalAfterRetryBudgetExhausted)
{
    m_master.blockJobId = "job-stuck";
    m_master.failEventTimes = 10;  // 持续失败，超过重试预算
    MasterSessionOptions options = MakeOptions();
    options.eventFlushDeadline = std::chrono::milliseconds(3000);
    options.eventRetryInterval = std::chrono::milliseconds(20);
    options.maxEventRetries = 3;
    MasterSession session(options);
    ASSERT_TRUE(session.Start(m_plugins, m_tasks));

    WorkerTaskEvent stuckEvent;
    stuckEvent.jobId = "job-stuck";
    stuckEvent.state = TaskExecutionState::kFailed;
    stuckEvent.errorMessage = "Worker stopping";
    stuckEvent.eventRevision = 1;
    session.Publish(stuckEvent);
    m_master.WaitForEventEntry();

    std::thread stopThread([&session]() { session.Stop(); });
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    m_master.ReleaseEvents();
    stopThread.join();

    // 重试预算耗尽是合同规定的确定失败条件：丢弃该事件但仍完成注销
    EXPECT_EQ(1, m_master.unregisterCount.load());
    EXPECT_EQ(0, m_master.eventCount.load());
    EXPECT_EQ(1 + 3, m_master.EventAttempts("job-stuck"));  // 首次 + 3 次重试
}

TEST_F(MasterSessionTest, TerminalEventsEvictNonTerminalAndRespectHardCapacity)
{
    m_master.blockJobId = "blocker";
    MasterSessionOptions options = MakeOptions();
    options.eventQueueCapacity = 4;
    options.terminalEventReserve = 1;  // 运行期准入上限 = 4 - 1 = 3（在途事件计入）
    options.eventFlushDeadline = std::chrono::milliseconds(3000);
    MasterSession session(options);
    ASSERT_TRUE(session.Start(m_plugins, m_tasks));

    WorkerTaskEvent blocker;
    blocker.jobId = "blocker";
    blocker.state = TaskExecutionState::kRunning;
    blocker.eventRevision = 1;
    session.Publish(blocker);
    m_master.WaitForEventEntry();

    // 在途 blocker 计入容量：非终态占满运行期准入上限（3）后新非终态被拒绝；
    // 终态驱逐最旧非终态；队列全为终态且达到运行期上限时，新终态被拒绝（保留区仅停机阶段开放）
    for (int index = 0; index < 3; ++index) {
        WorkerTaskEvent running;
        running.jobId = "running-" + std::to_string(index);
        running.state = TaskExecutionState::kRunning;
        running.eventRevision = 1;
        session.Publish(running);
    }
    WorkerTaskEvent terminalZero;
    terminalZero.jobId = "terminal-0";
    terminalZero.state = TaskExecutionState::kFailed;
    terminalZero.errorMessage = "Worker stopping";
    terminalZero.eventRevision = 1;
    EXPECT_EQ(MasterSession::PublishAdmission::kAccepted, session.Publish(terminalZero));
    WorkerTaskEvent terminalOne;
    terminalOne.jobId = "terminal-1";
    terminalOne.state = TaskExecutionState::kFailed;
    terminalOne.errorMessage = "Worker stopping";
    terminalOne.eventRevision = 1;
    EXPECT_EQ(MasterSession::PublishAdmission::kAccepted, session.Publish(terminalOne));
    WorkerTaskEvent terminalTwo;
    terminalTwo.jobId = "terminal-2";
    terminalTwo.state = TaskExecutionState::kFailed;
    terminalTwo.errorMessage = "Worker stopping";
    terminalTwo.eventRevision = 1;
    EXPECT_EQ(MasterSession::PublishAdmission::kRejected, session.Publish(terminalTwo));

    m_master.ReleaseEvents();
    // 队列始终有界：terminal-0/1 驱逐两个非终态后送达，terminal-2 被运行期上限拒绝
    ASSERT_TRUE(WaitUntil([this]() { return m_master.eventCount.load() >= 3; }, std::chrono::milliseconds(3000)));
    session.Stop();
    EXPECT_EQ(1, m_master.EventAttempts("terminal-0"));
    EXPECT_EQ(1, m_master.EventAttempts("terminal-1"));
    EXPECT_EQ(0, m_master.EventAttempts("terminal-2"));
    EXPECT_EQ(0, m_master.EventAttempts("running-2"));
    EXPECT_EQ(0, m_master.EventAttempts("running-0"));
    EXPECT_EQ(0, m_master.EventAttempts("running-1"));
}

TEST_F(MasterSessionTest, StopDeliversAllTerminalEventsFromTaskServiceStop)
{
    constexpr std::size_t kTaskCount = 8;
    MasterSessionOptions options = MakeOptions();
    options.eventFlushDeadline = std::chrono::milliseconds(3000);
    // 容量不变式：保留区 = 活动绑定数上界，停机终态必然可入队
    options.eventQueueCapacity = 2 * kTaskCount;
    options.terminalEventReserve = kTaskCount;
    MasterSession session(options);

    // 与生产一致：TaskService 事件回调构造期固定接线到 Session
    TaskServiceCallbacks callbacks;
    callbacks.taskEvent = [&session](const WorkerTaskEvent& event) { session.Publish(event); };
    TaskServiceOptions taskOptions;
    taskOptions.maxTasks = kTaskCount;
    TaskService tasks(taskOptions, m_plugins, callbacks);

    // 注册不可达插件：StartTask 仅建立绑定，终态由 TaskService.Stop 统一产生
    worker::RegisterPluginCommand command;
    command.instanceId = "instance-stop";
    command.rpcEndpoint = "127.0.0.1:1";
    command.processId = 12345;
    command.protocolVersion = 3;
    command.descriptor.identity.key.id = 1001;
    command.descriptor.identity.key.type = worker::PluginKind::kHost;
    command.descriptor.contractDigest = "digest-1001";
    command.descriptor.capabilities = {"calculate"};
    ASSERT_EQ(RegisterStatus::kRegistered, m_directory.Register(command).status);

    ASSERT_TRUE(session.Start(m_plugins, tasks));
    for (std::size_t index = 0; index < kTaskCount; ++index) {
        const TaskStartResult result = tasks.StartTask({"job-stop-" + std::to_string(index), "host/1001", "{}"});
        ASSERT_EQ(ResultCode::kOk, result.status.code);
    }

    // 生产停机顺序：Session 先进入刷新阶段（保留区开放），TaskService.Stop
    // 产生全部终态事件，Session 最终刷新并注销
    session.PrepareStop();
    tasks.Stop();
    session.Stop();

    EXPECT_EQ(1, m_master.unregisterCount.load());
    EXPECT_EQ(static_cast<int>(kTaskCount), m_master.eventCount.load());
    const auto sequence = m_master.Sequence();
    const auto unregisterPosition = std::find(sequence.begin(), sequence.end(), "unregister");
    ASSERT_NE(sequence.end(), unregisterPosition);
    for (std::size_t index = 0; index < kTaskCount; ++index) {
        const auto eventPosition =
            std::find(sequence.begin(), sequence.end(), "event:job-stop-" + std::to_string(index));
        ASSERT_NE(sequence.end(), eventPosition);
        EXPECT_LT(eventPosition, unregisterPosition);
    }
}

TEST_F(MasterSessionTest, StopReserveAdmitsActiveTerminalsBeyondStaleBacklog)
{
    m_master.blockJobId = "stale-0";  // 楔住事件线程，保持队列积压状态（在途计入容量）
    MasterSessionOptions options = MakeOptions();
    options.eventQueueCapacity = 5;
    options.terminalEventReserve = 2;  // = maxTasks：停机保留 2 槽，运行期准入上限 = 3
    options.eventFlushDeadline = std::chrono::milliseconds(3000);
    MasterSession session(options);
    ASSERT_TRUE(session.Start(m_plugins, m_tasks));

    const auto makeTerminal = [](const std::string& jobId) {
        WorkerTaskEvent event;
        event.jobId = jobId;
        event.state = TaskExecutionState::kFailed;
        event.errorMessage = "task failed";
        event.eventRevision = 1;
        return event;
    };

    // stale-0 在途阻塞；运行期历史终态积压到准入上限（3）：第 4 个被拒绝，不占用保留区
    EXPECT_EQ(MasterSession::PublishAdmission::kAccepted, session.Publish(makeTerminal("stale-0")));
    m_master.WaitForEventEntry();
    EXPECT_EQ(MasterSession::PublishAdmission::kAccepted, session.Publish(makeTerminal("stale-1")));
    EXPECT_EQ(MasterSession::PublishAdmission::kAccepted, session.Publish(makeTerminal("stale-2")));
    EXPECT_EQ(MasterSession::PublishAdmission::kRejected, session.Publish(makeTerminal("stale-3")));

    // 停机阶段：保留区放行 ≤ maxTasks 的活动任务终态；超出保留区仍被拒绝
    session.PrepareStop();
    EXPECT_EQ(MasterSession::PublishAdmission::kAccepted, session.Publish(makeTerminal("active-0")));
    EXPECT_EQ(MasterSession::PublishAdmission::kAccepted, session.Publish(makeTerminal("active-1")));
    EXPECT_EQ(MasterSession::PublishAdmission::kRejected, session.Publish(makeTerminal("active-2")));

    std::thread stopThread([&session]() { session.Stop(); });
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    m_master.ReleaseEvents();
    stopThread.join();

    // 已接纳的 5 个终态全部在注销前送达；被拒绝的 2 个从未发送
    EXPECT_EQ(1, m_master.unregisterCount.load());
    EXPECT_EQ(5, m_master.eventCount.load());
    EXPECT_EQ(0, m_master.EventAttempts("stale-3"));
    EXPECT_EQ(0, m_master.EventAttempts("active-2"));
    const auto sequence = m_master.Sequence();
    const auto unregisterPosition = std::find(sequence.begin(), sequence.end(), "unregister");
    ASSERT_NE(sequence.end(), unregisterPosition);
    for (const char* jobId : {"stale-0", "stale-1", "stale-2", "active-0", "active-1"}) {
        const auto eventPosition = std::find(sequence.begin(), sequence.end(), std::string("event:") + jobId);
        ASSERT_NE(sequence.end(), eventPosition);
        EXPECT_LT(eventPosition, unregisterPosition);
    }
}

TEST_F(MasterSessionTest, SlowPrepareDoesNotConsumeFlushBudget)
{
    // 快照 RPC 阻塞超过 flush 预算：预算必须从 Stop()（生产者完成）起算，
    // PrepareStop 阶段耗时不得导致事件线程提前退出、停机终态无人发送
    m_master.blockSnapshot = true;
    MasterSessionOptions options = MakeOptions();
    options.eventFlushDeadline = std::chrono::milliseconds(300);
    MasterSession session(options);
    ASSERT_TRUE(session.Start(m_plugins, m_tasks));
    m_master.WaitForSnapshotEntry();

    std::thread prepareThread([&session]() { session.PrepareStop(); });
    std::this_thread::sleep_for(std::chrono::milliseconds(500));  // 超过 flush 预算

    WorkerTaskEvent terminal;
    terminal.jobId = "slow-active";
    terminal.state = TaskExecutionState::kFailed;
    terminal.errorMessage = "Worker stopping";
    terminal.eventRevision = 1;
    EXPECT_EQ(MasterSession::PublishAdmission::kAccepted, session.Publish(terminal));

    m_master.ReleaseSnapshot();
    prepareThread.join();
    session.Stop();

    EXPECT_EQ(1, m_master.unregisterCount.load());
    EXPECT_EQ(1, m_master.EventAttempts("slow-active"));
    const auto sequence = m_master.Sequence();
    const auto eventPosition = std::find(sequence.begin(), sequence.end(), "event:slow-active");
    const auto unregisterPosition = std::find(sequence.begin(), sequence.end(), "unregister");
    ASSERT_NE(sequence.end(), eventPosition);
    ASSERT_NE(sequence.end(), unregisterPosition);
    EXPECT_LT(eventPosition, unregisterPosition);
}

TEST_F(MasterSessionTest, InFlightRetryNeverExceedsCapacityOrDuplicatesOrder)
{
    m_master.blockJobId = "job-x";
    m_master.failEventTimes = 1;  // job-x 首次 RPC 注入临时失败
    MasterSessionOptions options = MakeOptions();
    options.eventQueueCapacity = 4;
    options.terminalEventReserve = 1;  // 运行期准入上限 = 3（在途计入）
    options.eventRetryInterval = std::chrono::milliseconds(20);
    MasterSession session(options);
    ASSERT_TRUE(session.Start(m_plugins, m_tasks));

    const auto makeRunning = [](const std::string& jobId, std::uint64_t revision) {
        WorkerTaskEvent event;
        event.jobId = jobId;
        event.state = TaskExecutionState::kRunning;
        event.eventRevision = revision;
        return event;
    };

    // job-x 在途（计入容量）：队列再入 2 个即达上限，第 4 个被拒绝
    EXPECT_EQ(MasterSession::PublishAdmission::kAccepted, session.Publish(makeRunning("job-x", 1)));
    m_master.WaitForEventEntry();
    EXPECT_EQ(MasterSession::PublishAdmission::kAccepted, session.Publish(makeRunning("job-a", 1)));
    EXPECT_EQ(MasterSession::PublishAdmission::kAccepted, session.Publish(makeRunning("job-b", 1)));
    EXPECT_EQ(MasterSession::PublishAdmission::kRejected, session.Publish(makeRunning("job-c", 1)));

    // 在途期间同 Job 新修订按合并处理（不新增队列节点，不突破容量）
    EXPECT_EQ(MasterSession::PublishAdmission::kCoalesced, session.Publish(makeRunning("job-x", 2)));

    // 首次 RPC 临时失败后重试：无需重新准入，队列不突破上限、不产生重复顺序节点
    m_master.ReleaseEvents();
    ASSERT_TRUE(WaitUntil([this]() { return m_master.eventCount.load() >= 3; }, std::chrono::milliseconds(3000)));
    session.Stop();

    EXPECT_EQ(2, m_master.EventAttempts("job-x"));  // 1 次注入失败 + 1 次重试成功
    EXPECT_EQ(1, m_master.EventAttempts("job-a"));
    EXPECT_EQ(1, m_master.EventAttempts("job-b"));
    EXPECT_EQ(0, m_master.EventAttempts("job-c"));
    // job-x 仅按最新修订投递一次（无重复顺序节点导致的重复投递）
    const auto events = m_master.RecordedEvents();
    int jobXDeliveries = 0;
    for (const auto& event : events) {
        if (event.job_id() == "job-x" && event.event_revision() == 2U) {
            ++jobXDeliveries;
        }
    }
    EXPECT_EQ(1, jobXDeliveries);
}

TEST_F(MasterSessionTest, OldRevisionPermanentFailureDoesNotDropNewTerminalRevision)
{
    m_master.blockJobId = "job-updated";
    m_master.nextEventCode = dcp::v1::OPERATION_CODE_INVALID_ARGUMENT;
    MasterSessionOptions options = MakeOptions();
    options.eventFlushDeadline = std::chrono::milliseconds(3000);
    MasterSession session(options);
    ASSERT_TRUE(session.Start(m_plugins, m_tasks));

    WorkerTaskEvent running;
    running.jobId = "job-updated";
    running.state = TaskExecutionState::kRunning;
    running.eventRevision = 1;
    ASSERT_EQ(MasterSession::PublishAdmission::kAccepted, session.Publish(running));
    m_master.WaitForEventEntry();

    // 旧修订 RPC 在途期间进入停机准备，并合并同 Job 的新终态修订。
    session.PrepareStop();
    WorkerTaskEvent terminal;
    terminal.jobId = "job-updated";
    terminal.state = TaskExecutionState::kFailed;
    terminal.errorMessage = "Worker stopping";
    terminal.eventRevision = 2;
    ASSERT_EQ(MasterSession::PublishAdmission::kCoalesced, session.Publish(terminal));

    // 旧 rev1 返回确定失败时，不得删除尚未发送的 terminal rev2。
    std::thread stopThread([&session]() { session.Stop(); });
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    m_master.ReleaseEvents();
    stopThread.join();

    EXPECT_EQ(1, m_master.unregisterCount.load());
    EXPECT_EQ(2, m_master.EventAttempts("job-updated"));
    EXPECT_EQ(1, m_master.eventCount.load());
    const auto events = m_master.RecordedEvents();
    ASSERT_EQ(2U, events.size());
    EXPECT_EQ(1U, events[0].event_revision());
    EXPECT_EQ(2U, events[1].event_revision());
    EXPECT_EQ(dcp::v1::JOB_STATE_FAILED, events[1].state());

    const auto sequence = m_master.Sequence();
    const auto terminalPosition = std::find(sequence.rbegin(), sequence.rend(), "event:job-updated");
    const auto unregisterPosition = std::find(sequence.begin(), sequence.end(), "unregister");
    ASSERT_NE(sequence.rend(), terminalPosition);
    ASSERT_NE(sequence.end(), unregisterPosition);
    EXPECT_LT(std::prev(terminalPosition.base()), unregisterPosition);
}

TEST_F(MasterSessionTest, StopConcurrentWithPublishersDeliversAcceptedTerminals)
{
    MasterSessionOptions options = MakeOptions();
    options.eventFlushDeadline = std::chrono::milliseconds(10000);
    options.eventRetryInterval = std::chrono::milliseconds(10);
    MasterSession session(options);
    ASSERT_TRUE(session.Start(m_plugins, m_tasks));

    std::atomic<bool> halt{false};
    std::atomic<int> sequence{0};
    std::mutex acceptedMutex;
    std::unordered_set<std::string> acceptedTerminalJobs;
    std::vector<std::thread> publishers;
    for (int threadIndex = 0; threadIndex < 4; ++threadIndex) {
        publishers.emplace_back([&]() {
            while (!halt.load(std::memory_order_relaxed)) {
                const int id = sequence.fetch_add(1, std::memory_order_relaxed);
                WorkerTaskEvent event;
                event.jobId = "stress-" + std::to_string(id);
                event.state = id % 2 == 0 ? TaskExecutionState::kFailed : TaskExecutionState::kRunning;
                event.eventRevision = 1;
                if (session.Publish(event) == MasterSession::PublishAdmission::kAccepted &&
                    event.state == TaskExecutionState::kFailed) {
                    std::lock_guard<std::mutex> lock(acceptedMutex);
                    acceptedTerminalJobs.insert(event.jobId);
                }
            }
        });
    }

    // 生产者持续发布期间并发停机：不得死锁、不得丢失已接纳终态
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    session.Stop();
    halt.store(true, std::memory_order_relaxed);
    for (auto& publisher : publishers) {
        publisher.join();
    }

    EXPECT_EQ(1, m_master.unregisterCount.load());
    const auto events = m_master.RecordedEvents();
    std::unordered_set<std::string> deliveredTerminalJobs;
    for (const auto& event : events) {
        if (event.state() == dcp::v1::JOB_STATE_FAILED) {
            deliveredTerminalJobs.insert(event.job_id());
        }
    }
    for (const auto& jobId : acceptedTerminalJobs) {
        EXPECT_TRUE(deliveredTerminalJobs.count(jobId) > 0) << "已接纳终态未送达: " << jobId;
    }
}

TEST_F(MasterSessionTest, PublishAfterStopIsRejected)
{
    MasterSession session(MakeOptions());
    ASSERT_TRUE(session.Start(m_plugins, m_tasks));
    session.Stop();

    WorkerTaskEvent event;
    event.jobId = "late-job";
    event.state = TaskExecutionState::kSucceeded;
    event.eventRevision = 1;
    EXPECT_EQ(MasterSession::PublishAdmission::kRejected, session.Publish(event));

    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    EXPECT_EQ(0, m_master.eventCount.load());
}

}  // namespace
}  // namespace dcp
