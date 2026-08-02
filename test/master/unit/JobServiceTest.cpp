/**
 * @file JobServiceTest.cpp
 * @brief JobService 单元测试
 *
 * 使用本地 fake Worker RPC 服务器验证 Job 创建、分发、刷新和失效收敛。
 */

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <utility>

#include <gtest/gtest.h>

#include "Job/JobService.h"
#include "Job/JobRegistry.h"
#include "Runtime/RuntimeDb.h"
#include "Worker/WorkerService.h"
#include "Worker/WorkerTaskClient.h"
#include "support/WorkerTaskTestServer.h"

namespace dcp {
namespace {

class JobServiceTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        ASSERT_TRUE(m_taskServer.Start());
        WorkerTaskClientOptions clientOptions;
        clientOptions.connectTimeoutMs = 100;
        clientOptions.timeoutMs = 100;
        clientOptions.maxRetry = 0;
        clientOptions.getTaskTimeoutMs = 100;
        m_taskClient = std::make_unique<WorkerTaskClient>(clientOptions);
    }

    void TearDown() override
    {
        m_taskClient.reset();
        m_taskServer.Stop();
    }

    /** @brief 注册一个指向 fake 服务器的 Worker 路由 */
    void RegisterFakeRoute(WorkerService& service)
    {
        service.RegisterWorker(m_taskServer.Endpoint(), "instance-a");
        WorkerSnapshot snapshot;
        snapshot.endpoint = m_taskServer.Endpoint();
        snapshot.workerInstanceId = "instance-a";
        snapshot.revision = 1;
        snapshot.supportedRouteKeys.push_back("model/7");
        snapshot.maxTasks = 4;
        ASSERT_TRUE(service.ApplySnapshot(snapshot).IsAccepted());
    }

    /** @brief 构建绑定 m_taskClient 的执行端口 */
    JobExecutionPort MakePort()
    {
        auto* clientPtr = m_taskClient.get();
        JobExecutionPort port;
        port.startTask = [clientPtr](const WorkerDispatchTarget& target, const StartTaskCommand& cmd) {
            return clientPtr->StartTask(target, cmd);
        };
        port.calculate = [clientPtr](const WorkerDispatchTarget& target, const CalculateCommand& cmd) {
            return clientPtr->CalculateTask(target, cmd);
        };
        port.getTask = [clientPtr](const WorkerDispatchTarget& target, const QueryTaskCommand& cmd) {
            return clientPtr->GetTask(target, cmd);
        };
        return port;
    }

    test::WorkerTaskTestServer m_taskServer;
    std::unique_ptr<WorkerTaskClient> m_taskClient;
    RuntimeDbOptions m_dbOptions{"/tmp/dcp_test_job_service.db", "master"};
    RuntimeDb m_runtimeDb{m_dbOptions};
};

TEST_F(JobServiceTest, MissingRouteCreatesQueryableFailedJob)
{
    JobRegistry registry;
    WorkerService service({}, registry, m_runtimeDb);
    JobService manager(registry, service, MakePort());
    ASSERT_TRUE(manager.Start());

    const RouteJobStartResult result = manager.StartJob("model/missing", "{}");

    EXPECT_EQ(JobEventCode::kNotFound, result.code);
    EXPECT_FALSE(result.jobId.empty());
    const auto record = manager.GetJob(result.jobId);
    ASSERT_TRUE(record.has_value());
    EXPECT_EQ(JobState::kFailed, record->state);
    EXPECT_EQ(100U, record->progressPercent);
    EXPECT_EQ("route_key 没有可用 Worker", record->errorMessage);
    EXPECT_TRUE(record->workerEndpoint.empty());
    EXPECT_TRUE(record->workerInstanceId.empty());
}

TEST_F(JobServiceTest, UnavailableRouteCreatesQueryableFailedJob)
{
    JobRegistry registry;
    WorkerService service({}, registry, m_runtimeDb);
    service.RegisterWorker("worker-a", "instance-a");
    WorkerSnapshot snapshot;
    snapshot.endpoint = "worker-a";
    snapshot.workerInstanceId = "instance-a";
    snapshot.revision = 1;
    snapshot.supportedRouteKeys.push_back("model/7");
    snapshot.activeTasks = 4;
    snapshot.maxTasks = 4;
    ASSERT_TRUE(service.ApplySnapshot(snapshot).IsAccepted());
    JobService manager(registry, service, MakePort());
    ASSERT_TRUE(manager.Start());

    const RouteJobStartResult result = manager.StartJob("model/7", "{}");

    EXPECT_EQ(JobEventCode::kUnavailable, result.code);
    const auto record = manager.GetJob(result.jobId);
    ASSERT_TRUE(record.has_value());
    EXPECT_EQ(JobState::kFailed, record->state);
    EXPECT_EQ("支持 route_key 的 Worker 均已满载", record->errorMessage);
    EXPECT_TRUE(record->workerEndpoint.empty());
}

TEST_F(JobServiceTest, CreatesPendingRecordAndDispatches)
{
    JobRegistry registry;
    WorkerService service({}, registry, m_runtimeDb);
    RegisterFakeRoute(service);
    JobService manager(registry, service, MakePort());
    ASSERT_TRUE(manager.Start());

    const RouteJobStartResult result = manager.StartJob("model/7", "{}");

    EXPECT_EQ(JobEventCode::kOk, result.code);
    EXPECT_FALSE(result.jobId.empty());
    EXPECT_EQ(result.jobId, m_taskServer.lastJobId);
}

TEST_F(JobServiceTest, DispatchFailureFailsJob)
{
    m_taskServer.startCode = dcp::v1::OPERATION_CODE_UNAVAILABLE;
    JobRegistry registry;
    WorkerService service({}, registry, m_runtimeDb);
    RegisterFakeRoute(service);
    JobService manager(registry, service, MakePort());
    ASSERT_TRUE(manager.Start());

    const RouteJobStartResult result = manager.StartJob("model/7", "{}");

    EXPECT_EQ(JobEventCode::kUnavailable, result.code);
    const auto record = registry.FindJob(result.jobId);
    ASSERT_TRUE(record.has_value());
    EXPECT_EQ(JobState::kFailed, record->state);
}

TEST_F(JobServiceTest, QueryRefreshesNonTerminalStaleJobs)
{
    JobRegistry registry;
    WorkerService service({}, registry, m_runtimeDb);
    RegisterFakeRoute(service);
    JobService manager(registry, service, MakePort(), std::chrono::milliseconds(1000), std::chrono::milliseconds(0));
    ASSERT_TRUE(manager.Start());
    const RouteJobStartResult started = manager.StartJob("model/7", "{}");
    ASSERT_EQ(JobEventCode::kOk, started.code);

    // GetTask 返回 SUCCEEDED
    const auto record = manager.GetJob(started.jobId);
    ASSERT_TRUE(record.has_value());
    EXPECT_EQ(JobState::kSucceeded, record->state);
}

TEST_F(JobServiceTest, QueryBeforeRefreshThresholdUsesCachedProjection)
{
    JobRegistry registry;
    WorkerService service({}, registry, m_runtimeDb);
    RegisterFakeRoute(service);
    JobService manager(registry, service, MakePort(), std::chrono::seconds(1), std::chrono::hours(1));
    ASSERT_TRUE(manager.Start());
    const RouteJobStartResult started = manager.StartJob("model/7", "{}");

    const auto record = manager.GetJob(started.jobId);

    ASSERT_TRUE(record.has_value());
    EXPECT_EQ(JobState::kRunning, record->state);
}

TEST_F(JobServiceTest, UnavailableBoundWorkerFailsJobOnQuery)
{
    JobRegistry registry;
    WorkerService service({}, registry, m_runtimeDb);
    RegisterFakeRoute(service);
    JobService manager(registry, service, MakePort(), std::chrono::milliseconds(1000), std::chrono::milliseconds(0));
    ASSERT_TRUE(manager.Start());
    const RouteJobStartResult started = manager.StartJob("model/7", "{}");
    ASSERT_EQ(JobEventCode::kOk, started.code);
    service.UnregisterWorker(m_taskServer.Endpoint(), "instance-a");

    const auto record = manager.GetJob(started.jobId);

    ASSERT_TRUE(record.has_value());
    EXPECT_EQ(JobState::kFailed, record->state);
}

TEST_F(JobServiceTest, LifecycleStartAndStopAreIdempotent)
{
    JobRegistry registry;
    WorkerService service({}, registry, m_runtimeDb);
    JobService manager(registry, service, MakePort(), std::chrono::milliseconds(1));

    EXPECT_TRUE(manager.Start());
    EXPECT_TRUE(manager.Start());
    manager.Stop();
    manager.Stop();
}

TEST_F(JobServiceTest, StopInterruptsLongSweepWait)
{
    JobRegistry registry;
    WorkerService service({}, registry, m_runtimeDb);
    JobService manager(registry, service, MakePort(), std::chrono::milliseconds::max());
    ASSERT_TRUE(manager.Start());
    std::this_thread::sleep_for(std::chrono::milliseconds(10));

    const auto stopStartedAt = std::chrono::steady_clock::now();
    manager.Stop();
    const auto stopElapsed = std::chrono::steady_clock::now() - stopStartedAt;

    EXPECT_LT(stopElapsed, std::chrono::milliseconds(500));
}

TEST_F(JobServiceTest, MaintenanceRemovesExpiredSessionAndFailsItsJobs)
{
    auto now = std::chrono::steady_clock::time_point{};
    WorkerServiceOptions serviceOptions;
    serviceOptions.snapshotTtl = std::chrono::seconds(10);
    serviceOptions.firstSnapshotGracePeriod = std::chrono::seconds(10);
    serviceOptions.clockNow = [&now]() { return now; };
    JobRegistry registry;
    WorkerService service(serviceOptions, registry, m_runtimeDb);
    RegisterFakeRoute(service);
    JobService manager(registry, service, MakePort());
    ASSERT_TRUE(manager.Start());
    const RouteJobStartResult started = manager.StartJob("model/7", "{}");
    ASSERT_EQ(JobEventCode::kOk, started.code);
    now += std::chrono::seconds(11);

    manager.SweepUnavailableWorkers();

    EXPECT_FALSE(service.HasWorker(m_taskServer.Endpoint()));
    const auto record = registry.FindJob(started.jobId);
    ASSERT_TRUE(record.has_value());
    EXPECT_EQ(JobState::kFailed, record->state);
    EXPECT_EQ("绑定 Worker 快照已过期", record->errorMessage);
}

TEST_F(JobServiceTest, InstanceMismatchOnDispatchInvalidatesSession)
{
    m_taskServer.startCode = dcp::v1::OPERATION_CODE_UNAVAILABLE;
    m_taskServer.startFailureReason = dcp::v1::WORKER_FAILURE_REASON_INSTANCE_MISMATCH;
    JobRegistry registry;
    WorkerService service({}, registry, m_runtimeDb);
    RegisterFakeRoute(service);
    JobService manager(registry, service, MakePort());
    ASSERT_TRUE(manager.Start());

    const RouteJobStartResult result = manager.StartJob("model/7", "{}");

    EXPECT_EQ(JobEventCode::kUnavailable, result.code);
    // 实例不匹配应触发会话失效
    EXPECT_FALSE(service.HasWorker(m_taskServer.Endpoint()));
}

TEST_F(JobServiceTest, RejectsStartBeforeLifecycleStart)
{
    JobRegistry registry;
    WorkerService service({}, registry, m_runtimeDb);
    RegisterFakeRoute(service);
    JobService manager(registry, service, MakePort());

    const RouteJobStartResult result = manager.StartJob("model/7", "{}");

    EXPECT_EQ(JobEventCode::kUnavailable, result.code);
    EXPECT_TRUE(result.jobId.empty());
    EXPECT_EQ(0U, m_taskServer.startCallCount.load());
}

TEST_F(JobServiceTest, StopRejectsNewStartWithoutRpc)
{
    JobRegistry registry;
    WorkerService service({}, registry, m_runtimeDb);
    RegisterFakeRoute(service);
    JobService manager(registry, service, MakePort());
    ASSERT_TRUE(manager.Start());
    manager.Stop();

    const RouteJobStartResult result = manager.StartJob("model/7", "{}");

    EXPECT_EQ(JobEventCode::kUnavailable, result.code);
    EXPECT_TRUE(result.jobId.empty());
    EXPECT_EQ(0U, m_taskServer.startCallCount.load());
}

TEST_F(JobServiceTest, RetriesJobIdCollisionWithoutRemovingExistingJob)
{
    JobRegistry registry;
    WorkerService service({}, registry, m_runtimeDb);
    RegisterFakeRoute(service);
    JobRecord existing;
    existing.jobId = "collision";
    existing.routeKey = "model/7";
    existing.workerEndpoint = m_taskServer.Endpoint();
    existing.workerInstanceId = "instance-a";
    ASSERT_TRUE(registry.CreatePendingJob(existing));
    std::size_t generatedCount = 0;
    JobService manager(registry, service, MakePort(), JobServiceOptions{},
                       [&generatedCount]() { return generatedCount++ == 0 ? "collision" : "unique-job"; });
    ASSERT_TRUE(manager.Start());

    const RouteJobStartResult result = manager.StartJob("model/7", "{}");

    EXPECT_EQ(JobEventCode::kOk, result.code);
    EXPECT_EQ("unique-job", result.jobId);
    EXPECT_TRUE(registry.FindJob("collision").has_value());
    EXPECT_EQ("unique-job", m_taskServer.lastJobId);
}

TEST_F(JobServiceTest, InvalidFetchedSnapshotKeepsReconcileItem)
{
    JobRegistry registry;
    WorkerService service({}, registry, m_runtimeDb);
    RegisterFakeRoute(service);
    JobExecutionPort port;
    port.startTask = [](const WorkerDispatchTarget&, const StartTaskCommand&) {
        return StartTaskResult{WorkerCallStatus::kIndeterminate, "响应未知"};
    };
    port.calculate = [](const WorkerDispatchTarget&, const CalculateCommand&) { return CalculateResult{}; };
    port.getTask = [](const WorkerDispatchTarget&, const QueryTaskCommand&) {
        QueryTaskResult result;
        result.status = WorkerCallStatus::kOk;
        result.fetched = true;
        result.state = JobState::kRunning;
        result.progressPercent = 101;
        return result;
    };
    JobServiceOptions options;
    options.refreshStaleThreshold = std::chrono::milliseconds(0);
    options.reconcileInitialBackoff = std::chrono::seconds(10);
    options.reconcileMaxBackoff = std::chrono::seconds(10);
    JobService manager(registry, service, std::move(port), options, []() { return "pending-job"; });
    ASSERT_TRUE(manager.Start());
    const RouteJobStartResult started = manager.StartJob("model/7", "{}");
    ASSERT_EQ(JobEventCode::kUnavailable, started.code);

    const auto record = manager.GetJob(started.jobId);

    ASSERT_TRUE(record.has_value());
    EXPECT_EQ(JobState::kPending, record->state);
    EXPECT_EQ(1U, manager.ReconcileItemCount());
}

TEST_F(JobServiceTest, FullReconcileQueueRejectsBeforeSecondRpc)
{
    JobRegistry registry;
    WorkerService service({}, registry, m_runtimeDb);
    RegisterFakeRoute(service);
    std::uint32_t startCalls = 0;
    JobExecutionPort port;
    port.startTask = [&startCalls](const WorkerDispatchTarget&, const StartTaskCommand&) {
        ++startCalls;
        return StartTaskResult{WorkerCallStatus::kIndeterminate, "响应未知"};
    };
    port.calculate = [](const WorkerDispatchTarget&, const CalculateCommand&) { return CalculateResult{}; };
    port.getTask = [](const WorkerDispatchTarget&, const QueryTaskCommand&) { return QueryTaskResult{}; };
    JobServiceOptions options;
    options.maxReconcileSlots = 1;
    options.reconcileInitialBackoff = std::chrono::seconds(10);
    options.reconcileMaxBackoff = std::chrono::seconds(10);
    std::uint32_t generatedId = 0;
    JobService manager(registry, service, std::move(port), options,
                       [&generatedId]() { return "job-" + std::to_string(++generatedId); });
    ASSERT_TRUE(manager.Start());
    ASSERT_EQ(JobEventCode::kUnavailable, manager.StartJob("model/7", "{}").code);

    const RouteJobStartResult second = manager.StartJob("model/7", "{}");

    EXPECT_EQ(JobEventCode::kUnavailable, second.code);
    EXPECT_TRUE(second.jobId.empty());
    EXPECT_EQ(1U, startCalls);
    EXPECT_EQ(1U, manager.ReconcileItemCount());
}

TEST_F(JobServiceTest, LostStartResponseReconcilesUsingOriginalRequest)
{
    m_taskServer.dropStartResponse.store(true);
    JobRegistry registry;
    WorkerService service({}, registry, m_runtimeDb);
    RegisterFakeRoute(service);
    JobServiceOptions options;
    options.reconcileInitialBackoff = std::chrono::milliseconds(5);
    options.reconcileMaxBackoff = std::chrono::milliseconds(5);
    JobService manager(registry, service, MakePort(), options, []() { return "reconcile-job"; });
    ASSERT_TRUE(manager.Start());
    const RouteJobStartResult started = manager.StartJob("model/7", R"({"input":1})");
    ASSERT_EQ(JobEventCode::kUnavailable, started.code);
    ASSERT_EQ(1U, manager.ReconcileItemCount());

    m_taskServer.dropStartResponse.store(false);
    for (int attempt = 0; attempt < 100 && manager.ReconcileItemCount() != 0; ++attempt) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }

    EXPECT_EQ(0U, manager.ReconcileItemCount());
    EXPECT_GE(m_taskServer.startCallCount.load(), 2U);
    EXPECT_EQ("reconcile-job", m_taskServer.lastJobId);
    EXPECT_EQ("instance-a", m_taskServer.lastExpectedWorkerInstanceId);
    EXPECT_EQ(R"({"input":1})", m_taskServer.lastPayloadJson);
}

TEST_F(JobServiceTest, UnverifiableAlreadyExistsIsRejected)
{
    m_taskServer.startCode = dcp::v1::OPERATION_CODE_ALREADY_EXISTS;
    JobRegistry registry;
    WorkerService service({}, registry, m_runtimeDb);
    RegisterFakeRoute(service);
    JobService manager(registry, service, MakePort());
    ASSERT_TRUE(manager.Start());

    const RouteJobStartResult result = manager.StartJob("model/7", R"({"input":"different"})");

    EXPECT_EQ(JobEventCode::kInvalidArgument, result.code);
    const auto record = registry.FindJob(result.jobId);
    ASSERT_TRUE(record.has_value());
    EXPECT_EQ(JobState::kFailed, record->state);
}

TEST_F(JobServiceTest, EventBeforeInitialResponseDoesNotRestoreReservation)
{
    JobRegistry registry;
    WorkerService service({}, registry, m_runtimeDb);
    RegisterFakeRoute(service);
    std::mutex callMutex;
    std::condition_variable callCondition;
    bool callEntered = false;
    bool releaseCall = false;
    JobExecutionPort port;
    port.startTask = [&](const WorkerDispatchTarget&, const StartTaskCommand&) {
        std::unique_lock<std::mutex> lock(callMutex);
        callEntered = true;
        callCondition.notify_all();
        callCondition.wait(lock, [&]() { return releaseCall; });
        return StartTaskResult{WorkerCallStatus::kIndeterminate, "响应未知"};
    };
    port.calculate = [](const WorkerDispatchTarget&, const CalculateCommand&) { return CalculateResult{}; };
    port.getTask = [](const WorkerDispatchTarget&, const QueryTaskCommand&) { return QueryTaskResult{}; };
    JobService manager(registry, service, std::move(port), JobServiceOptions{}, []() { return "event-race-job"; });
    ASSERT_TRUE(manager.Start());
    RouteJobStartResult startResult;
    std::thread startThread([&]() { startResult = manager.StartJob("model/7", "{}"); });
    {
        std::unique_lock<std::mutex> lock(callMutex);
        ASSERT_TRUE(callCondition.wait_for(lock, std::chrono::seconds(1), [&]() { return callEntered; }));
    }

    WorkerJobEvent event;
    event.endpoint = m_taskServer.Endpoint();
    event.workerInstanceId = "instance-a";
    event.jobId = "event-race-job";
    event.revision = 1;
    event.state = JobState::kRunning;
    EXPECT_EQ(JobEventCode::kOk, manager.ApplyEvent(event).code);
    {
        std::lock_guard<std::mutex> lock(callMutex);
        releaseCall = true;
    }
    callCondition.notify_all();
    startThread.join();

    EXPECT_EQ(JobEventCode::kUnavailable, startResult.code);
    EXPECT_EQ(0U, manager.ReconcileItemCount());
    const auto record = registry.FindJob("event-race-job");
    ASSERT_TRUE(record.has_value());
    EXPECT_EQ(JobState::kRunning, record->state);
}

TEST_F(JobServiceTest, GetFailuresKeepReconcileAndValidSnapshotConverges)
{
    JobRegistry registry;
    WorkerService service({}, registry, m_runtimeDb);
    RegisterFakeRoute(service);
    WorkerCallStatus queryStatus = WorkerCallStatus::kTransportFailure;
    JobExecutionPort port;
    port.startTask = [](const WorkerDispatchTarget&, const StartTaskCommand&) {
        return StartTaskResult{WorkerCallStatus::kIndeterminate, "响应未知"};
    };
    port.calculate = [](const WorkerDispatchTarget&, const CalculateCommand&) { return CalculateResult{}; };
    port.getTask = [&queryStatus](const WorkerDispatchTarget&, const QueryTaskCommand&) {
        QueryTaskResult result;
        result.status = queryStatus;
        if (queryStatus == WorkerCallStatus::kOk) {
            result.fetched = true;
            result.state = JobState::kRunning;
            result.progressPercent = 10;
        }
        return result;
    };
    JobServiceOptions options;
    options.refreshStaleThreshold = std::chrono::milliseconds(0);
    options.reconcileInitialBackoff = std::chrono::seconds(10);
    options.reconcileMaxBackoff = std::chrono::seconds(10);
    JobService manager(registry, service, std::move(port), options, []() { return "query-job"; });
    ASSERT_TRUE(manager.Start());
    const RouteJobStartResult started = manager.StartJob("model/7", "{}");
    ASSERT_EQ(JobEventCode::kUnavailable, started.code);

    EXPECT_TRUE(manager.GetJob(started.jobId).has_value());
    EXPECT_EQ(1U, manager.ReconcileItemCount());
    queryStatus = WorkerCallStatus::kNotFound;
    EXPECT_TRUE(manager.GetJob(started.jobId).has_value());
    EXPECT_EQ(1U, manager.ReconcileItemCount());
    queryStatus = WorkerCallStatus::kOk;
    const auto converged = manager.GetJob(started.jobId);
    ASSERT_TRUE(converged.has_value());
    EXPECT_EQ(JobState::kRunning, converged->state);
    EXPECT_EQ(0U, manager.ReconcileItemCount());
}

TEST_F(JobServiceTest, ReconcileRemainsManagedAtMaximumBackoff)
{
    JobRegistry registry;
    WorkerService service({}, registry, m_runtimeDb);
    RegisterFakeRoute(service);
    std::atomic<std::uint32_t> startCalls{0};
    JobExecutionPort port;
    port.startTask = [&startCalls](const WorkerDispatchTarget&, const StartTaskCommand&) {
        startCalls.fetch_add(1, std::memory_order_relaxed);
        return StartTaskResult{WorkerCallStatus::kIndeterminate, "响应未知"};
    };
    port.calculate = [](const WorkerDispatchTarget&, const CalculateCommand&) { return CalculateResult{}; };
    port.getTask = [](const WorkerDispatchTarget&, const QueryTaskCommand&) { return QueryTaskResult{}; };
    JobServiceOptions options;
    options.reconcileInitialBackoff = std::chrono::milliseconds(1);
    options.reconcileBackoffMultiplier = 2;
    options.reconcileMaxBackoff = std::chrono::milliseconds(2);
    JobService manager(registry, service, std::move(port), options, []() { return "backoff-job"; });
    ASSERT_TRUE(manager.Start());
    ASSERT_EQ(JobEventCode::kUnavailable, manager.StartJob("model/7", "{}").code);
    for (int attempt = 0; attempt < 100 && startCalls.load() < 4; ++attempt) {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }

    EXPECT_GE(startCalls.load(), 4U);
    EXPECT_EQ(1U, manager.ReconcileItemCount());
    const auto record = registry.FindJob("backoff-job");
    ASSERT_TRUE(record.has_value());
    EXPECT_EQ(JobState::kPending, record->state);
}

}  // namespace
}  // namespace dcp
