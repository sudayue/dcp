#include <string>

#include <gtest/gtest.h>

#include "FakeWorkerExecutionPort.h"
#include "Worker/WorkerDirectory.h"
#include "Worker/WorkerRouter.h"

namespace dcp {
namespace {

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

void RegisterRoute(WorkerDirectory* directory, const std::string& endpoint, const std::string& instanceId,
                   const std::string& routeKey, std::uint32_t activeTasks = 0, std::uint32_t maxTasks = 4)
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
