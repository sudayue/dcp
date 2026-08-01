/**
 * @file JobManagerTest.cpp
 * @brief JobManager 单元测试
 *
 * 使用本地 fake Worker RPC 服务器验证 Job 创建、分发、刷新和失效收敛。
 */

#include <chrono>
#include <string>
#include <thread>

#include <gtest/gtest.h>

#include "Job/JobManager.h"
#include "Job/JobRegistry.h"
#include "Worker/WorkerService.h"
#include "Worker/WorkerTaskClient.h"
#include "support/WorkerTaskTestServer.h"

namespace dcp {
namespace {

class JobManagerTest : public ::testing::Test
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

    test::WorkerTaskTestServer m_taskServer;
    std::unique_ptr<WorkerTaskClient> m_taskClient;
};

TEST_F(JobManagerTest, MissingRouteCreatesQueryableFailedJob)
{
    JobRegistry registry;
    WorkerService service({}, registry);
    JobManager manager(registry, service, *m_taskClient);

    const RouteJobStartResult result = manager.StartJob("model/missing", "{}");

    EXPECT_EQ(dcp::v1::OPERATION_CODE_NOT_FOUND, result.code);
    EXPECT_FALSE(result.jobId.empty());
    const auto record = manager.GetJob(result.jobId);
    ASSERT_TRUE(record.has_value());
    EXPECT_EQ(dcp::v1::JOB_STATE_FAILED, record->state);
    EXPECT_EQ(100U, record->progressPercent);
    EXPECT_EQ("route_key 没有可用 Worker", record->errorMessage);
    EXPECT_TRUE(record->workerEndpoint.empty());
    EXPECT_TRUE(record->workerInstanceId.empty());
}

TEST_F(JobManagerTest, UnavailableRouteCreatesQueryableFailedJob)
{
    JobRegistry registry;
    WorkerService service({}, registry);
    service.RegisterWorker("worker-a", "instance-a");
    WorkerPluginSnapshot snapshot;
    snapshot.endpoint = "worker-a";
    snapshot.workerInstanceId = "instance-a";
    snapshot.revision = 1;
    snapshot.supportedRouteKeys.push_back("model/7");
    snapshot.activeTasks = 4;
    snapshot.maxTasks = 4;
    ASSERT_TRUE(service.ApplySnapshot(snapshot).IsAccepted());
    JobManager manager(registry, service, *m_taskClient);

    const RouteJobStartResult result = manager.StartJob("model/7", "{}");

    EXPECT_EQ(dcp::v1::OPERATION_CODE_UNAVAILABLE, result.code);
    const auto record = manager.GetJob(result.jobId);
    ASSERT_TRUE(record.has_value());
    EXPECT_EQ(dcp::v1::JOB_STATE_FAILED, record->state);
    EXPECT_EQ("支持 route_key 的 Worker 均已满载", record->errorMessage);
    EXPECT_TRUE(record->workerEndpoint.empty());
}

TEST_F(JobManagerTest, CreatesPendingRecordAndDispatches)
{
    JobRegistry registry;
    WorkerService service({}, registry);
    RegisterFakeRoute(service);
    JobManager manager(registry, service, *m_taskClient);

    const RouteJobStartResult result = manager.StartJob("model/7", "{}");

    EXPECT_EQ(dcp::v1::OPERATION_CODE_OK, result.code);
    EXPECT_FALSE(result.jobId.empty());
    EXPECT_EQ(result.jobId, m_taskServer.lastJobId);
}

TEST_F(JobManagerTest, DispatchFailureFailsJob)
{
    m_taskServer.startCode = dcp::v1::OPERATION_CODE_UNAVAILABLE;
    JobRegistry registry;
    WorkerService service({}, registry);
    RegisterFakeRoute(service);
    JobManager manager(registry, service, *m_taskClient);

    const RouteJobStartResult result = manager.StartJob("model/7", "{}");

    EXPECT_EQ(dcp::v1::OPERATION_CODE_UNAVAILABLE, result.code);
    const auto record = registry.FindJob(result.jobId);
    ASSERT_TRUE(record.has_value());
    EXPECT_EQ(dcp::v1::JOB_STATE_FAILED, record->state);
}

TEST_F(JobManagerTest, QueryRefreshesNonTerminalStaleJobs)
{
    JobRegistry registry;
    WorkerService service({}, registry);
    RegisterFakeRoute(service);
    JobManager manager(registry, service, *m_taskClient, std::chrono::milliseconds(1000),
                       std::chrono::milliseconds(0));
    const RouteJobStartResult started = manager.StartJob("model/7", "{}");
    ASSERT_EQ(dcp::v1::OPERATION_CODE_OK, started.code);

    // GetTask 返回 SUCCEEDED
    const auto record = manager.GetJob(started.jobId);
    ASSERT_TRUE(record.has_value());
    EXPECT_EQ(dcp::v1::JOB_STATE_SUCCEEDED, record->state);
}

TEST_F(JobManagerTest, QueryBeforeRefreshThresholdUsesCachedProjection)
{
    JobRegistry registry;
    WorkerService service({}, registry);
    RegisterFakeRoute(service);
    JobManager manager(registry, service, *m_taskClient, std::chrono::seconds(1), std::chrono::hours(1));
    const RouteJobStartResult started = manager.StartJob("model/7", "{}");

    const auto record = manager.GetJob(started.jobId);

    ASSERT_TRUE(record.has_value());
    EXPECT_EQ(dcp::v1::JOB_STATE_PENDING, record->state);
}

TEST_F(JobManagerTest, UnavailableBoundWorkerFailsJobOnQuery)
{
    JobRegistry registry;
    WorkerService service({}, registry);
    RegisterFakeRoute(service);
    JobManager manager(registry, service, *m_taskClient, std::chrono::milliseconds(1000),
                       std::chrono::milliseconds(0));
    const RouteJobStartResult started = manager.StartJob("model/7", "{}");
    ASSERT_EQ(dcp::v1::OPERATION_CODE_OK, started.code);
    service.UnregisterWorker(m_taskServer.Endpoint(), "instance-a");

    const auto record = manager.GetJob(started.jobId);

    ASSERT_TRUE(record.has_value());
    EXPECT_EQ(dcp::v1::JOB_STATE_FAILED, record->state);
}

TEST_F(JobManagerTest, LifecycleStartAndStopAreIdempotent)
{
    JobRegistry registry;
    WorkerService service({}, registry);
    JobManager manager(registry, service, *m_taskClient, std::chrono::milliseconds(1));

    EXPECT_TRUE(manager.Start());
    EXPECT_TRUE(manager.Start());
    manager.Stop();
    manager.Stop();
}

TEST_F(JobManagerTest, StopInterruptsLongSweepWait)
{
    JobRegistry registry;
    WorkerService service({}, registry);
    JobManager manager(registry, service, *m_taskClient, std::chrono::milliseconds::max());
    ASSERT_TRUE(manager.Start());
    std::this_thread::sleep_for(std::chrono::milliseconds(10));

    const auto stopStartedAt = std::chrono::steady_clock::now();
    manager.Stop();
    const auto stopElapsed = std::chrono::steady_clock::now() - stopStartedAt;

    EXPECT_LT(stopElapsed, std::chrono::milliseconds(500));
}

TEST_F(JobManagerTest, MaintenanceRemovesExpiredSessionAndFailsItsJobs)
{
    auto now = std::chrono::steady_clock::time_point{};
    WorkerServiceOptions serviceOptions;
    serviceOptions.snapshotTtl = std::chrono::seconds(10);
    serviceOptions.firstSnapshotGracePeriod = std::chrono::seconds(10);
    serviceOptions.clockNow = [&now]() { return now; };
    JobRegistry registry;
    WorkerService service(serviceOptions, registry);
    RegisterFakeRoute(service);
    JobManager manager(registry, service, *m_taskClient);
    const RouteJobStartResult started = manager.StartJob("model/7", "{}");
    ASSERT_EQ(dcp::v1::OPERATION_CODE_OK, started.code);
    now += std::chrono::seconds(11);

    manager.SweepUnavailableWorkers();

    EXPECT_FALSE(service.HasWorker(m_taskServer.Endpoint()));
    const auto record = registry.FindJob(started.jobId);
    ASSERT_TRUE(record.has_value());
    EXPECT_EQ(dcp::v1::JOB_STATE_FAILED, record->state);
    EXPECT_EQ("绑定 Worker 快照已过期", record->errorMessage);
}

TEST_F(JobManagerTest, InstanceMismatchOnDispatchInvalidatesSession)
{
    m_taskServer.startCode = dcp::v1::OPERATION_CODE_UNAVAILABLE;
    m_taskServer.startFailureReason = dcp::v1::WORKER_FAILURE_REASON_INSTANCE_MISMATCH;
    JobRegistry registry;
    WorkerService service({}, registry);
    RegisterFakeRoute(service);
    JobManager manager(registry, service, *m_taskClient);

    const RouteJobStartResult result = manager.StartJob("model/7", "{}");

    EXPECT_EQ(dcp::v1::OPERATION_CODE_UNAVAILABLE, result.code);
    // 实例不匹配应触发会话失效
    EXPECT_FALSE(service.HasWorker(m_taskServer.Endpoint()));
}

}  // namespace
}  // namespace dcp
