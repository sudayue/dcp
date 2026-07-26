#include <chrono>
#include <string>
#include <thread>

#include <gtest/gtest.h>

#include "FakeWorkerExecutionPort.h"
#include "Job/JobManager.h"
#include "Job/JobRegistry.h"
#include "Worker/WorkerDirectory.h"
#include "Worker/WorkerRouter.h"
#include "Worker/WorkerSessionInvalidator.h"

namespace dcp {
namespace {

void RegisterManagerRoute(WorkerDirectory* directory)
{
    directory->RegisterWorker("worker-a", "instance-a");
    WorkerPluginSnapshot snapshot;
    snapshot.endpoint = "worker-a";
    snapshot.workerInstanceId = "instance-a";
    snapshot.revision = 1;
    snapshot.supportedRouteKeys.push_back("model/7");
    snapshot.maxTasks = 4;
    ASSERT_TRUE(directory->ApplySnapshot(snapshot).IsAccepted());
}

TEST(JobManagerTest, MissingRouteCreatesQueryableFailedJob)
{
    WorkerDirectory directory;
    test::FakeWorkerExecutionPort execution;
    WorkerRouter router(directory, execution);
    JobRegistry registry;
    JobManager manager(registry, router);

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
    EXPECT_EQ(0, execution.startCount);
}

TEST(JobManagerTest, UnavailableRouteCreatesQueryableFailedJob)
{
    WorkerDirectory directory;
    directory.RegisterWorker("worker-a", "instance-a");
    WorkerPluginSnapshot snapshot;
    snapshot.endpoint = "worker-a";
    snapshot.workerInstanceId = "instance-a";
    snapshot.revision = 1;
    snapshot.supportedRouteKeys.push_back("model/7");
    snapshot.activeTasks = 4;
    snapshot.maxTasks = 4;
    ASSERT_TRUE(directory.ApplySnapshot(snapshot).IsAccepted());
    test::FakeWorkerExecutionPort execution;
    WorkerRouter router(directory, execution);
    JobRegistry registry;
    JobManager manager(registry, router);

    const RouteJobStartResult result = manager.StartJob("model/7", "{}");

    EXPECT_EQ(dcp::v1::OPERATION_CODE_UNAVAILABLE, result.code);
    const auto record = manager.GetJob(result.jobId);
    ASSERT_TRUE(record.has_value());
    EXPECT_EQ(dcp::v1::JOB_STATE_FAILED, record->state);
    EXPECT_EQ("支持 route_key 的 Worker 均已满载", record->errorMessage);
    EXPECT_TRUE(record->workerEndpoint.empty());
    EXPECT_EQ(0, execution.startCount);
}

TEST(JobManagerTest, CreatesPendingRecordBeforeDispatch)
{
    WorkerDirectory directory;
    RegisterManagerRoute(&directory);
    test::FakeWorkerExecutionPort execution;
    WorkerRouter router(directory, execution);
    JobRegistry registry;
    JobManager manager(registry, router);
    bool recordExistedDuringDispatch = false;
    execution.beforeStartReturn = [&](const StartTaskCommand& command) {
        const auto record = registry.FindJob(command.jobId);
        recordExistedDuringDispatch = record.has_value() && record->workerEndpoint == command.target.endpoint;
    };

    const RouteJobStartResult result = manager.StartJob("model/7", "{}");

    EXPECT_EQ(dcp::v1::OPERATION_CODE_OK, result.code);
    EXPECT_TRUE(recordExistedDuringDispatch);
    EXPECT_EQ(1, execution.startCount);
}

TEST(JobManagerTest, RegistryInsertFailureDoesNotCallWorker)
{
    WorkerDirectory directory;
    RegisterManagerRoute(&directory);
    test::FakeWorkerExecutionPort execution;
    WorkerRouter router(directory, execution);
    JobRegistry registry;
    JobRecord existingRecord;
    existingRecord.jobId = "fixed-job";
    existingRecord.routeKey = "model/7";
    existingRecord.workerEndpoint = "worker-a";
    existingRecord.workerInstanceId = "instance-a";
    ASSERT_TRUE(registry.CreatePendingJob(existingRecord));
    JobManager manager(registry, router, std::chrono::seconds(1), std::chrono::seconds(2),
                       []() { return "fixed-job"; });

    const RouteJobStartResult result = manager.StartJob("model/7", "{}");

    EXPECT_EQ(dcp::v1::OPERATION_CODE_INTERNAL_ERROR, result.code);
    EXPECT_TRUE(result.jobId.empty());
    EXPECT_EQ(0, execution.startCount);
}

TEST(JobManagerTest, PendingJobIdCollisionRetriesWithoutReselectingOrRedispatching)
{
    WorkerDirectory directory;
    RegisterManagerRoute(&directory);
    directory.RegisterWorker("worker-b", "instance-b");
    WorkerPluginSnapshot secondSnapshot;
    secondSnapshot.endpoint = "worker-b";
    secondSnapshot.workerInstanceId = "instance-b";
    secondSnapshot.revision = 1;
    secondSnapshot.supportedRouteKeys.push_back("model/7");
    secondSnapshot.maxTasks = 4;
    ASSERT_TRUE(directory.ApplySnapshot(secondSnapshot).IsAccepted());
    test::FakeWorkerExecutionPort execution;
    WorkerRouter router(directory, execution);
    JobRegistry registry;
    JobRecord existingRecord;
    existingRecord.jobId = "duplicate-job";
    existingRecord.routeKey = "model/7";
    existingRecord.workerEndpoint = "worker-a";
    existingRecord.workerInstanceId = "instance-a";
    ASSERT_TRUE(registry.CreatePendingJob(existingRecord));
    int generationCount = 0;
    JobManager manager(registry, router, std::chrono::seconds(1), std::chrono::seconds(2), [&generationCount]() {
        ++generationCount;
        return generationCount == 1 ? "duplicate-job" : "unique-job";
    });

    const RouteJobStartResult result = manager.StartJob("model/7", "{}");

    EXPECT_EQ(dcp::v1::OPERATION_CODE_OK, result.code);
    EXPECT_EQ("unique-job", result.jobId);
    EXPECT_EQ(2, generationCount);
    EXPECT_EQ(1, execution.startCount);
    const auto insertedRecord = registry.FindJob("unique-job");
    ASSERT_TRUE(insertedRecord.has_value());
    EXPECT_EQ(execution.lastStartCommand.target.endpoint, insertedRecord->workerEndpoint);
    const WorkerRouteSelectionResult nextSelection = router.ResolveRoute("model/7");
    ASSERT_TRUE(nextSelection.target.has_value());
    EXPECT_NE(execution.lastStartCommand.target.endpoint, nextSelection.target->endpoint);
}

TEST(JobManagerTest, FailedJobIdCollisionRetriesAndRemainsQueryable)
{
    WorkerDirectory directory;
    test::FakeWorkerExecutionPort execution;
    WorkerRouter router(directory, execution);
    JobRegistry registry;
    ASSERT_TRUE(registry.CreateFailedJob("duplicate-job", "model/existing", "已有失败记录"));
    int generationCount = 0;
    JobManager manager(registry, router, std::chrono::seconds(1), std::chrono::seconds(2), [&generationCount]() {
        ++generationCount;
        return generationCount == 1 ? "duplicate-job" : "unique-job";
    });

    const RouteJobStartResult result = manager.StartJob("model/missing", "{}");

    EXPECT_EQ(dcp::v1::OPERATION_CODE_NOT_FOUND, result.code);
    EXPECT_EQ("unique-job", result.jobId);
    EXPECT_EQ(2, generationCount);
    EXPECT_EQ(0, execution.startCount);
    const auto record = manager.GetJob("unique-job");
    ASSERT_TRUE(record.has_value());
    EXPECT_EQ(dcp::v1::JOB_STATE_FAILED, record->state);
    EXPECT_EQ("route_key 没有可用 Worker", record->errorMessage);
}

TEST(JobManagerTest, FailedJobIdCollisionExhaustionReturnsNoJobId)
{
    WorkerDirectory directory;
    test::FakeWorkerExecutionPort execution;
    WorkerRouter router(directory, execution);
    JobRegistry registry;
    ASSERT_TRUE(registry.CreateFailedJob("duplicate-job", "model/existing", "已有失败记录"));
    int generationCount = 0;
    JobManager manager(registry, router, std::chrono::seconds(1), std::chrono::seconds(2), [&generationCount]() {
        ++generationCount;
        return "duplicate-job";
    });

    const RouteJobStartResult result = manager.StartJob("model/missing", "{}");

    EXPECT_EQ(dcp::v1::OPERATION_CODE_INTERNAL_ERROR, result.code);
    EXPECT_EQ("无法创建 Job 记录", result.message);
    EXPECT_TRUE(result.jobId.empty());
    EXPECT_EQ(3, generationCount);
    EXPECT_EQ(1U, registry.JobCount());
    EXPECT_EQ(0, execution.startCount);
}

TEST(JobManagerTest, DispatchFailureFailsOnceWithoutRetryOrWorkerSwitch)
{
    WorkerDirectory directory;
    RegisterManagerRoute(&directory);
    test::FakeWorkerExecutionPort execution;
    execution.startResult = {dcp::v1::OPERATION_CODE_UNAVAILABLE, "dispatch failed"};
    WorkerRouter router(directory, execution);
    JobRegistry registry;
    JobManager manager(registry, router);

    const RouteJobStartResult result = manager.StartJob("model/7", "{}");

    EXPECT_EQ(dcp::v1::OPERATION_CODE_UNAVAILABLE, result.code);
    EXPECT_EQ(1, execution.startCount);
    const auto record = registry.FindJob(result.jobId);
    ASSERT_TRUE(record.has_value());
    EXPECT_EQ(dcp::v1::JOB_STATE_FAILED, record->state);
    EXPECT_EQ("dispatch failed", record->errorMessage);
}

TEST(JobManagerTest, TerminalEventBeforeDispatchReturnWinsOverFailure)
{
    WorkerDirectory directory;
    RegisterManagerRoute(&directory);
    test::FakeWorkerExecutionPort execution;
    execution.startResult = {dcp::v1::OPERATION_CODE_UNAVAILABLE, "late failure"};
    WorkerRouter router(directory, execution);
    JobRegistry registry;
    JobManager manager(registry, router);
    execution.beforeStartReturn = [&](const StartTaskCommand& command) {
        dcp::v1::ReportJobEventRequest event;
        event.set_endpoint(command.target.endpoint);
        event.set_worker_instance_id(command.target.workerInstanceId);
        event.set_job_id(command.jobId);
        event.set_event_revision(1);
        event.set_state(dcp::v1::JOB_STATE_SUCCEEDED);
        event.set_progress_percent(100);
        ASSERT_EQ(dcp::v1::OPERATION_CODE_OK, registry.ApplyWorkerEvent(event, true).code);
    };

    const RouteJobStartResult result = manager.StartJob("model/7", "{}");

    ASSERT_TRUE(registry.FindJob(result.jobId).has_value());
    EXPECT_EQ(dcp::v1::JOB_STATE_SUCCEEDED, registry.FindJob(result.jobId)->state);
}

TEST(JobManagerTest, QueryRefreshesOnlyNonTerminalStaleJobsWithFetchedSnapshot)
{
    WorkerDirectory directory;
    RegisterManagerRoute(&directory);
    test::FakeWorkerExecutionPort execution;
    WorkerRouter router(directory, execution);
    JobRegistry registry;
    JobManager manager(registry, router, std::chrono::milliseconds(1000), std::chrono::milliseconds(0));
    const RouteJobStartResult started = manager.StartJob("model/7", "{}");
    ASSERT_EQ(dcp::v1::OPERATION_CODE_OK, started.code);

    EXPECT_TRUE(manager.GetJob(started.jobId).has_value());
    EXPECT_EQ(1, execution.getCount);
    execution.refreshResult.fetched = true;
    execution.refreshResult.state = dcp::v1::JOB_STATE_SUCCEEDED;
    execution.refreshResult.progressPercent = 100;
    EXPECT_EQ(dcp::v1::JOB_STATE_SUCCEEDED, manager.GetJob(started.jobId)->state);
    EXPECT_EQ(2, execution.getCount);

    EXPECT_EQ(dcp::v1::JOB_STATE_SUCCEEDED, manager.GetJob(started.jobId)->state);
    EXPECT_EQ(2, execution.getCount);
}

TEST(JobManagerTest, QueryBeforeRefreshThresholdUsesCachedProjection)
{
    WorkerDirectory directory;
    RegisterManagerRoute(&directory);
    test::FakeWorkerExecutionPort execution;
    WorkerRouter router(directory, execution);
    JobRegistry registry;
    JobManager manager(registry, router, std::chrono::seconds(1), std::chrono::hours(1));
    const RouteJobStartResult started = manager.StartJob("model/7", "{}");

    const auto record = manager.GetJob(started.jobId);

    ASSERT_TRUE(record.has_value());
    EXPECT_EQ(dcp::v1::JOB_STATE_PENDING, record->state);
    EXPECT_EQ(0, execution.getCount);
}

TEST(JobManagerTest, UnavailableBoundWorkerFailsJobOnQuery)
{
    WorkerDirectory directory;
    RegisterManagerRoute(&directory);
    test::FakeWorkerExecutionPort execution;
    WorkerRouter router(directory, execution);
    JobRegistry registry;
    JobManager manager(registry, router, std::chrono::milliseconds(1000), std::chrono::milliseconds(0));
    const RouteJobStartResult started = manager.StartJob("model/7", "{}");
    ASSERT_TRUE(directory.UnregisterWorker("worker-a", "instance-a"));

    const auto record = manager.GetJob(started.jobId);

    ASSERT_TRUE(record.has_value());
    EXPECT_EQ(dcp::v1::JOB_STATE_FAILED, record->state);
    EXPECT_EQ(0, execution.getCount);
}

TEST(JobManagerTest, WorkerRefreshInstanceMismatchFailsBoundJob)
{
    WorkerDirectory directory;
    RegisterManagerRoute(&directory);
    test::FakeWorkerExecutionPort execution;
    execution.refreshResult.code = dcp::v1::OPERATION_CODE_UNAVAILABLE;
    execution.refreshResult.message = "Worker 实例已变更";
    WorkerRouter router(directory, execution);
    JobRegistry registry;
    JobManager manager(registry, router, std::chrono::milliseconds(1000), std::chrono::milliseconds(0));
    const RouteJobStartResult started = manager.StartJob("model/7", "{}");

    const auto record = manager.GetJob(started.jobId);

    ASSERT_TRUE(record.has_value());
    EXPECT_EQ(dcp::v1::JOB_STATE_FAILED, record->state);
    EXPECT_EQ("Worker 实例已变更", record->errorMessage);
    EXPECT_EQ(1, execution.getCount);
}

TEST(JobManagerTest, LifecycleStartAndStopAreIdempotent)
{
    WorkerDirectory directory;
    test::FakeWorkerExecutionPort execution;
    WorkerRouter router(directory, execution);
    JobRegistry registry;
    JobManager manager(registry, router, std::chrono::milliseconds(1));

    EXPECT_TRUE(manager.Start());
    EXPECT_TRUE(manager.Start());
    manager.Stop();
    manager.Stop();
}

TEST(JobManagerTest, StopInterruptsLongSweepWait)
{
    WorkerDirectory directory;
    test::FakeWorkerExecutionPort execution;
    WorkerRouter router(directory, execution);
    JobRegistry registry;
    JobManager manager(registry, router, std::chrono::milliseconds::max());
    ASSERT_TRUE(manager.Start());
    std::this_thread::sleep_for(std::chrono::milliseconds(10));

    const auto stopStartedAt = std::chrono::steady_clock::now();
    manager.Stop();
    const auto stopElapsed = std::chrono::steady_clock::now() - stopStartedAt;

    EXPECT_LT(stopElapsed, std::chrono::milliseconds(500));
}

TEST(JobManagerTest, MaintenanceRemovesExpiredSessionAndFailsItsJobs)
{
    auto now = std::chrono::steady_clock::time_point{};
    WorkerDirectoryOptions directoryOptions;
    directoryOptions.snapshotTtl = std::chrono::seconds(10);
    directoryOptions.firstSnapshotGracePeriod = std::chrono::seconds(10);
    directoryOptions.clockNow = [&now]() { return now; };
    WorkerDirectory directory(directoryOptions);
    RegisterManagerRoute(&directory);
    test::FakeWorkerExecutionPort execution;
    JobRegistry registry;
    WorkerSessionInvalidator invalidator(directory, registry);
    WorkerRouter router(directory, execution, invalidator);
    JobManager manager(registry, router, invalidator);
    const RouteJobStartResult started = manager.StartJob("model/7", "{}");
    ASSERT_EQ(dcp::v1::OPERATION_CODE_OK, started.code);
    now += std::chrono::seconds(11);

    manager.SweepUnavailableWorkers();

    EXPECT_FALSE(directory.HasWorker("worker-a"));
    const auto record = registry.FindJob(started.jobId);
    ASSERT_TRUE(record.has_value());
    EXPECT_EQ(dcp::v1::JOB_STATE_FAILED, record->state);
    EXPECT_EQ("绑定 Worker 快照已过期", record->errorMessage);
}

}  // namespace
}  // namespace dcp
