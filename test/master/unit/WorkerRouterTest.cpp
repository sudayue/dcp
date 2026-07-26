#include <string>

#include <gtest/gtest.h>

#include "FakeWorkerExecutionPort.h"
#include "Job/JobRegistry.h"
#include "Worker/WorkerDirectory.h"
#include "Worker/WorkerRouter.h"
#include "Worker/WorkerSessionInvalidator.h"

namespace dcp {
namespace {

void RegisterRoute(WorkerDirectory* directory, const std::string& endpoint, const std::string& instanceId,
                   const std::string& routeKey, std::uint32_t activeTasks = 0, std::uint32_t maxTasks = 4);

TEST(WorkerRouterTest, ExecutionResultTypesPreserveDefaultSemantics)
{
    const RouteCalculationDispatchResult calculationResult;
    const RefreshTaskResult refreshResult;

    EXPECT_EQ(dcp::v1::OPERATION_CODE_UNAVAILABLE, calculationResult.code);
    EXPECT_TRUE(calculationResult.result.fields().empty());
    EXPECT_FALSE(refreshResult.fetched);
    EXPECT_EQ(dcp::v1::OPERATION_CODE_UNSPECIFIED, refreshResult.code);
    EXPECT_EQ(dcp::v1::JOB_STATE_UNSPECIFIED, refreshResult.state);
    EXPECT_TRUE(refreshResult.result.fields().empty());
}

TEST(WorkerRouterTest, InstanceMismatchInvalidatesSessionAndFailsOnlyBoundJobs)
{
    WorkerDirectory directory;
    RegisterRoute(&directory, "worker-a", "instance-a", "model/7");
    RegisterRoute(&directory, "worker-b", "instance-b", "model/8");
    JobRegistry registry;
    JobRecord oldSessionJob;
    oldSessionJob.jobId = "job-a";
    oldSessionJob.routeKey = "model/7";
    oldSessionJob.workerEndpoint = "worker-a";
    oldSessionJob.workerInstanceId = "instance-a";
    ASSERT_TRUE(registry.CreatePendingJob(oldSessionJob));
    JobRecord otherSessionJob;
    otherSessionJob.jobId = "job-b";
    otherSessionJob.routeKey = "model/8";
    otherSessionJob.workerEndpoint = "worker-b";
    otherSessionJob.workerInstanceId = "instance-b";
    ASSERT_TRUE(registry.CreatePendingJob(otherSessionJob));
    WorkerSessionInvalidator invalidator(directory, registry);
    test::FakeWorkerExecutionPort execution;
    execution.calculateResult.code = dcp::v1::OPERATION_CODE_UNAVAILABLE;
    execution.calculateResult.failureReason = WorkerCallFailureReason::kInstanceMismatch;
    WorkerRouter router(directory, execution, invalidator);

    const RouteCalculationDispatchResult result = router.Calculate("model/7", "{}");

    EXPECT_EQ(dcp::v1::OPERATION_CODE_UNAVAILABLE, result.code);
    EXPECT_FALSE(directory.HasWorker("worker-a"));
    EXPECT_TRUE(directory.HasWorker("worker-b"));
    EXPECT_EQ(dcp::v1::JOB_STATE_FAILED, registry.FindJob("job-a")->state);
    EXPECT_EQ(dcp::v1::JOB_STATE_PENDING, registry.FindJob("job-b")->state);
}

TEST(WorkerRouterTest, NonMismatchFailureDoesNotInvalidateSession)
{
    WorkerDirectory directory;
    RegisterRoute(&directory, "worker-a", "instance-a", "model/7");
    JobRegistry registry;
    WorkerSessionInvalidator invalidator(directory, registry);
    test::FakeWorkerExecutionPort execution;
    execution.calculateResult.code = dcp::v1::OPERATION_CODE_UNAVAILABLE;
    WorkerRouter router(directory, execution, invalidator);

    for (const auto failureReason : {WorkerCallFailureReason::kTransportFailure,
                                     WorkerCallFailureReason::kCapacityExhausted, WorkerCallFailureReason::kUnavailable,
                                     WorkerCallFailureReason::kWorkerRejected, WorkerCallFailureReason::kInternal}) {
        execution.calculateResult.failureReason = failureReason;
        router.Calculate("model/7", "{}");
        EXPECT_TRUE(directory.HasWorker("worker-a"));
    }
}

TEST(WorkerRouterTest, StartTaskAndGetTaskMismatchInvalidateSession)
{
    for (const bool useGetTask : {false, true}) {
        WorkerDirectory directory;
        RegisterRoute(&directory, "worker-a", "instance-a", "model/7");
        JobRegistry registry;
        WorkerSessionInvalidator invalidator(directory, registry);
        test::FakeWorkerExecutionPort execution;
        execution.startResult = {dcp::v1::OPERATION_CODE_UNAVAILABLE, "实例变化",
                                 WorkerCallFailureReason::kInstanceMismatch};
        execution.refreshResult.code = dcp::v1::OPERATION_CODE_UNAVAILABLE;
        execution.refreshResult.failureReason = WorkerCallFailureReason::kInstanceMismatch;
        WorkerRouter router(directory, execution, invalidator);

        if (useGetTask) {
            router.GetTask({"worker-a", "instance-a"}, "job-a");
        } else {
            router.StartTask({"worker-a", "instance-a"}, "job-a", "model/7", "{}");
        }

        EXPECT_FALSE(directory.HasWorker("worker-a"));
    }
}

TEST(WorkerRouterTest, InstanceMismatchDoesNotDeleteReplacementAndRepeatedInvalidationPreservesTerminalJob)
{
    WorkerDirectory directory;
    RegisterRoute(&directory, "worker-a", "instance-a", "model/7");
    JobRegistry registry;
    JobRecord record;
    record.jobId = "job-a";
    record.routeKey = "model/7";
    record.workerEndpoint = "worker-a";
    record.workerInstanceId = "instance-a";
    ASSERT_TRUE(registry.CreatePendingJob(record));
    WorkerSessionInvalidator invalidator(directory, registry);
    test::FakeWorkerExecutionPort execution;
    execution.startResult = {dcp::v1::OPERATION_CODE_UNAVAILABLE, "实例变化",
                             WorkerCallFailureReason::kInstanceMismatch};
    execution.beforeStartReturn = [&directory](const StartTaskCommand&) {
        directory.RegisterWorker("worker-a", "instance-b");
    };
    WorkerRouter router(directory, execution, invalidator);

    router.StartTask({"worker-a", "instance-a"}, "job-a", "model/7", "{}");
    const auto firstFailure = registry.FindJob("job-a");
    ASSERT_TRUE(firstFailure.has_value());
    invalidator.Invalidate({"worker-a", "instance-a"}, "不应覆盖终态");

    EXPECT_TRUE(directory.HasWorker("worker-a"));
    WorkerPluginSnapshot replacementSnapshot;
    replacementSnapshot.endpoint = "worker-a";
    replacementSnapshot.workerInstanceId = "instance-b";
    replacementSnapshot.revision = 1;
    replacementSnapshot.supportedRouteKeys.push_back("model/7");
    replacementSnapshot.maxTasks = 4;
    EXPECT_TRUE(directory.ApplySnapshot(replacementSnapshot).IsAccepted());
    const auto repeatedFailure = registry.FindJob("job-a");
    ASSERT_TRUE(repeatedFailure.has_value());
    EXPECT_EQ("Worker 实例已变更", repeatedFailure->errorMessage);
}

TEST(WorkerRouterTest, UnavailableBeforeGetTaskReturnsExplicitUnavailable)
{
    WorkerDirectory directory;
    RegisterRoute(&directory, "worker-a", "instance-a", "model/7");
    JobRegistry registry;
    WorkerSessionInvalidator invalidator(directory, registry);
    test::FakeWorkerExecutionPort execution;
    WorkerRouter router(directory, execution, invalidator);
    ASSERT_TRUE(directory.UnregisterWorker("worker-a", "instance-a"));

    const RefreshTaskResult result = router.GetTask(WorkerDispatchTarget{"worker-a", "instance-a"}, "job-a");

    EXPECT_FALSE(result.fetched);
    EXPECT_EQ(dcp::v1::OPERATION_CODE_UNAVAILABLE, result.code);
    EXPECT_EQ(WorkerCallFailureReason::kUnavailable, result.failureReason);
    EXPECT_EQ(0, execution.getCount);
}

void RegisterRoute(WorkerDirectory* directory, const std::string& endpoint, const std::string& instanceId,
                   const std::string& routeKey, std::uint32_t activeTasks, std::uint32_t maxTasks)
{
    directory->RegisterWorker(endpoint, instanceId);
    WorkerPluginSnapshot snapshot;
    snapshot.endpoint = endpoint;
    snapshot.workerInstanceId = instanceId;
    snapshot.revision = 1;
    snapshot.supportedRouteKeys.push_back(routeKey);
    snapshot.activeTasks = activeTasks;
    snapshot.maxTasks = maxTasks;
    ASSERT_TRUE(directory->ApplySnapshot(snapshot).IsAccepted());
}

TEST(WorkerRouterTest, PreservesSelectionStatusAndCalculatesOnSelectedWorker)
{
    WorkerDirectory directory;
    test::FakeWorkerExecutionPort execution;
    execution.calculateResult.code = dcp::v1::OPERATION_CODE_OK;
    WorkerRouter router(directory, execution);

    EXPECT_EQ(WorkerRouteSelectionStatus::kNotFound, router.ResolveRoute("model/7").status);
    RegisterRoute(&directory, "worker-full", "instance-full", "model/7", 4, 4);
    EXPECT_EQ(WorkerRouteSelectionStatus::kUnavailable, router.ResolveRoute("model/7").status);
    RegisterRoute(&directory, "worker-ready", "instance-ready", "model/7");

    const RouteCalculationDispatchResult result = router.Calculate("model/7", R"({"input":1})");

    EXPECT_EQ(dcp::v1::OPERATION_CODE_OK, result.code);
    EXPECT_EQ(1, execution.calculateCount);
    EXPECT_EQ("worker-ready", execution.lastCalculateCommand.target.endpoint);
    EXPECT_EQ("model/7", execution.lastCalculateCommand.routeKey);
}

TEST(WorkerRouterTest, FixedWorkerCallsNeverReselect)
{
    WorkerDirectory directory;
    RegisterRoute(&directory, "worker-a", "instance-a", "model/7");
    RegisterRoute(&directory, "worker-b", "instance-b", "model/7");
    test::FakeWorkerExecutionPort execution;
    WorkerRouter router(directory, execution);
    const WorkerDispatchTarget fixedTarget{"worker-a", "instance-a"};

    EXPECT_EQ(dcp::v1::OPERATION_CODE_OK, router.StartTask(fixedTarget, "job-a", "model/7", "{}").code);
    EXPECT_EQ("worker-a", execution.lastStartCommand.target.endpoint);
    EXPECT_EQ(1, execution.startCount);

    ASSERT_TRUE(directory.UnregisterWorker("worker-a", "instance-a"));
    EXPECT_EQ(dcp::v1::OPERATION_CODE_UNAVAILABLE, router.StartTask(fixedTarget, "job-a", "model/7", "{}").code);
    EXPECT_EQ(1, execution.startCount);
}

TEST(WorkerRouterTest, GetTaskUsesFixedBindingAndInvalidCalculateDoesNotCallWorker)
{
    WorkerDirectory directory;
    RegisterRoute(&directory, "worker-a", "instance-a", "model/7");
    test::FakeWorkerExecutionPort execution;
    execution.refreshResult.fetched = true;
    execution.refreshResult.state = dcp::v1::JOB_STATE_RUNNING;
    WorkerRouter router(directory, execution);
    const WorkerDispatchTarget target{"worker-a", "instance-a"};

    EXPECT_TRUE(router.GetTask(target, "job-a").fetched);
    EXPECT_EQ("worker-a", execution.lastGetCommand.target.endpoint);
    EXPECT_EQ("job-a", execution.lastGetCommand.jobId);

    EXPECT_EQ(dcp::v1::OPERATION_CODE_INVALID_ARGUMENT, router.Calculate("bad//route", "{}").code);
    EXPECT_EQ(dcp::v1::OPERATION_CODE_INVALID_ARGUMENT, router.Calculate("model/7", "[]").code);
    EXPECT_EQ(0, execution.calculateCount);
}

}  // namespace
}  // namespace dcp
