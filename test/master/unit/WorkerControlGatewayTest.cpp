#include <string>

#include <gtest/gtest.h>

#include "FakeWorkerExecutionPort.h"
#include "Gateway/WorkerControlGateway.h"
#include "Job/JobManager.h"
#include "Job/JobRegistry.h"
#include "Worker/WorkerDirectory.h"
#include "Worker/WorkerRouter.h"

namespace dcp {
namespace {

void RegisterGatewayRoute(WorkerDirectory* directory)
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

TEST(WorkerControlGatewayTest, ProjectsEventAndFailsJobOnUnregister)
{
    WorkerDirectory directory;
    RegisterGatewayRoute(&directory);
    test::FakeWorkerExecutionPort execution;
    WorkerRouter router(directory, execution);
    JobRegistry registry;
    JobManager manager(registry, router);
    WorkerControlGateway gateway(&directory, &manager);
    const RouteJobStartResult started = manager.StartJob("model/7", "{}");
    ASSERT_EQ(dcp::v1::OPERATION_CODE_OK, started.code);

    dcp::v1::ReportJobEventRequest event;
    event.set_endpoint("worker-a");
    event.set_worker_instance_id("instance-a");
    event.set_job_id(started.jobId);
    event.set_event_revision(1);
    event.set_state(dcp::v1::JOB_STATE_RUNNING);
    dcp::v1::ReportJobEventResponse eventResponse;
    gateway.ReportJobEvent(event, &eventResponse);
    EXPECT_EQ(dcp::v1::OPERATION_CODE_OK, eventResponse.status().code());
    EXPECT_EQ(1U, eventResponse.accepted_revision());

    dcp::v1::UnregisterWorkerRequest unregisterRequest;
    unregisterRequest.set_endpoint("worker-a");
    unregisterRequest.set_worker_instance_id("instance-a");
    dcp::v1::UnregisterWorkerResponse unregisterResponse;
    gateway.UnregisterWorker(unregisterRequest, &unregisterResponse);
    ASSERT_EQ(0, unregisterResponse.code());
    const auto record = manager.GetJob(started.jobId);
    ASSERT_TRUE(record.has_value());
    EXPECT_EQ(dcp::v1::JOB_STATE_FAILED, record->state);
}

TEST(WorkerControlGatewayTest, ReturnsCurrentAcceptedSnapshotRevision)
{
    WorkerDirectory directory;
    WorkerControlGateway gateway(&directory);

    dcp::v1::ReportWorkerSnapshotRequest request;
    request.set_endpoint("worker-a");
    request.set_worker_instance_id("instance-a");
    request.set_revision(2);
    request.add_supported_route_keys("model/7");
    request.set_max_tasks(4);
    dcp::v1::ReportWorkerSnapshotResponse response;
    gateway.ReportWorkerSnapshot(request, &response);
    ASSERT_EQ(dcp::v1::OPERATION_CODE_OK, response.status().code());
    ASSERT_EQ(2U, response.accepted_revision());

    request.set_revision(1);
    gateway.ReportWorkerSnapshot(request, &response);
    EXPECT_EQ(dcp::v1::OPERATION_CODE_ALREADY_EXISTS, response.status().code());
    EXPECT_EQ(2U, response.accepted_revision());

    request.set_worker_instance_id("instance-old");
    request.set_revision(9);
    gateway.ReportWorkerSnapshot(request, &response);
    EXPECT_EQ(dcp::v1::OPERATION_CODE_INVALID_ARGUMENT, response.status().code());
    EXPECT_EQ(2U, response.accepted_revision());
}

TEST(WorkerControlGatewayTest, ReplacingWorkerSessionFailsBoundJobs)
{
    WorkerDirectory directory;
    RegisterGatewayRoute(&directory);
    test::FakeWorkerExecutionPort execution;
    WorkerRouter router(directory, execution);
    JobRegistry registry;
    JobManager manager(registry, router);
    WorkerControlGateway gateway(&directory, &manager);
    const RouteJobStartResult started = manager.StartJob("model/7", "{}");

    dcp::v1::RegisterWorkerRequest request;
    request.set_endpoint("worker-a");
    request.set_worker_instance_id("instance-b");
    dcp::v1::RegisterWorkerResponse response;
    gateway.RegisterWorker(request, &response);

    ASSERT_EQ(0, response.code());
    const auto record = manager.GetJob(started.jobId);
    ASSERT_TRUE(record.has_value());
    EXPECT_EQ(dcp::v1::JOB_STATE_FAILED, record->state);
    EXPECT_EQ("Worker 实例已替换", record->errorMessage);
}

TEST(WorkerControlGatewayTest, RejectsUnregisterWithoutInstanceId)
{
    WorkerDirectory directory;
    RegisterGatewayRoute(&directory);
    WorkerControlGateway gateway(&directory);
    dcp::v1::UnregisterWorkerRequest request;
    request.set_endpoint("worker-a");
    dcp::v1::UnregisterWorkerResponse response;

    gateway.UnregisterWorker(request, &response);

    EXPECT_EQ(1001, response.code());
    EXPECT_EQ("缺少 Worker endpoint 或 instance_id", response.message());
    EXPECT_TRUE(directory.HasWorker("worker-a"));
}

}  // namespace
}  // namespace dcp
