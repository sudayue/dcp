/**
 * @file JobServiceTest.cpp
 * @brief JobService 单元测试
 *
 * 使用本地 fake Worker RPC 服务器验证 Job 创建、分发、刷新和失效收敛。
 */

#include <chrono>
#include <string>
#include <thread>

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
        WorkerPluginSnapshot snapshot;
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
    WorkerPluginSnapshot snapshot;
    snapshot.endpoint = "worker-a";
    snapshot.workerInstanceId = "instance-a";
    snapshot.revision = 1;
    snapshot.supportedRouteKeys.push_back("model/7");
    snapshot.activeTasks = 4;
    snapshot.maxTasks = 4;
    ASSERT_TRUE(service.ApplySnapshot(snapshot).IsAccepted());
    JobService manager(registry, service, MakePort());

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

    const RouteJobStartResult result = manager.StartJob("model/7", "{}");

    EXPECT_EQ(JobEventCode::kUnavailable, result.code);
    // 实例不匹配应触发会话失效
    EXPECT_FALSE(service.HasWorker(m_taskServer.Endpoint()));
}

}  // namespace
}  // namespace dcp
