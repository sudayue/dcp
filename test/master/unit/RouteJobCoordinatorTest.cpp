#include <chrono>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "Gateway/WorkerControlGateway.h"
#include "Job/RouteJobCoordinator.h"
#include "Scheduler/LegacyRouteResolver.h"

namespace dcp {
namespace {

void RegisterWorkerRoute(WorkerDirectory* directory, const std::string& endpoint, const std::string& instanceId,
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

RouteJobDispatchResult AcceptTask(const WorkerDispatchTarget&, const std::string&, const std::string&,
                                  const std::string&)
{
    return {dcp::v1::OPERATION_CODE_OK, "ok"};
}

RouteCalculationDispatchResult CalculateTask(const WorkerDispatchTarget&, const std::string&, const std::string&)
{
    RouteCalculationDispatchResult result;
    result.code = dcp::v1::OPERATION_CODE_OK;
    result.message = "ok";
    (*result.result.mutable_fields())["value"].set_string_value("calculated");
    return result;
}

TEST(RouteJobCoordinatorTest, DistinguishesMissingRouteFromFullWorkers)
{
    WorkerDirectory directory;
    RouteJobCoordinator coordinator(&directory, AcceptTask);

    const RouteJobStartResult missing = coordinator.StartJob("model/7", "{}");
    EXPECT_EQ(dcp::v1::OPERATION_CODE_NOT_FOUND, missing.code);

    RegisterWorkerRoute(&directory, "worker-full", "instance-full", "model/7", 4, 4);
    const RouteJobStartResult full = coordinator.StartJob("model/7", "{}");
    EXPECT_EQ(dcp::v1::OPERATION_CODE_UNAVAILABLE, full.code);
}

TEST(RouteJobCoordinatorTest, SelectsLowerLoadWorkerAndKeepsBinding)
{
    WorkerDirectory directory;
    RegisterWorkerRoute(&directory, "worker-busy", "instance-busy", "model/7", 3, 4);
    RegisterWorkerRoute(&directory, "worker-ready", "instance-ready", "model/7", 1, 4);
    std::vector<std::string> dispatchedEndpoints;
    RouteJobCoordinator coordinator(
        &directory, [&](const WorkerDispatchTarget& target, const std::string&, const std::string&, const std::string&) {
            dispatchedEndpoints.push_back(target.endpoint);
            return RouteJobDispatchResult{dcp::v1::OPERATION_CODE_OK, "ok"};
        });

    const RouteJobStartResult result = coordinator.StartJob("model/7", "{}");

    ASSERT_EQ(dcp::v1::OPERATION_CODE_OK, result.code);
    ASSERT_EQ(1U, dispatchedEndpoints.size());
    EXPECT_EQ("worker-ready", dispatchedEndpoints.front());
    const auto record = coordinator.GetJob(result.jobId);
    ASSERT_TRUE(record.has_value());
    EXPECT_EQ("worker-ready", record->workerEndpoint);
    EXPECT_EQ("instance-ready", record->workerInstanceId);
}

TEST(RouteJobCoordinatorTest, EqualLoadWorkersUseRoundRobin)
{
    WorkerDirectory directory;
    RegisterWorkerRoute(&directory, "worker-a", "instance-a", "model/7", 1, 4);
    RegisterWorkerRoute(&directory, "worker-b", "instance-b", "model/7", 1, 4);

    const auto first = directory.SelectRouteForTask("model/7");
    const auto second = directory.SelectRouteForTask("model/7");

    ASSERT_TRUE(first.target.has_value());
    ASSERT_TRUE(second.target.has_value());
    EXPECT_NE(first.target->endpoint, second.target->endpoint);
}

TEST(RouteJobCoordinatorTest, RejectsWrongWorkerAndOldRevisionAndKeepsTerminalState)
{
    WorkerDirectory directory;
    RegisterWorkerRoute(&directory, "worker-a", "instance-a", "model/7");
    RouteJobCoordinator coordinator(&directory, AcceptTask);
    const RouteJobStartResult started = coordinator.StartJob("model/7", "{}");
    ASSERT_EQ(dcp::v1::OPERATION_CODE_OK, started.code);

    dcp::v1::ReportJobEventRequest event;
    event.set_endpoint("worker-a");
    event.set_worker_instance_id("instance-old");
    event.set_job_id(started.jobId);
    event.set_event_revision(1);
    event.set_state(dcp::v1::JOB_STATE_RUNNING);
    EXPECT_EQ(dcp::v1::OPERATION_CODE_INVALID_ARGUMENT, coordinator.ApplyEvent(event).code);

    event.set_worker_instance_id("instance-a");
    EXPECT_EQ(dcp::v1::OPERATION_CODE_OK, coordinator.ApplyEvent(event).code);
    EXPECT_EQ(dcp::v1::OPERATION_CODE_ALREADY_EXISTS, coordinator.ApplyEvent(event).code);

    event.set_event_revision(2);
    event.set_state(dcp::v1::JOB_STATE_SUCCEEDED);
    event.set_progress_percent(100);
    (*event.mutable_result()->mutable_fields())["value"].set_string_value("done");
    EXPECT_EQ(dcp::v1::OPERATION_CODE_OK, coordinator.ApplyEvent(event).code);

    event.set_event_revision(3);
    event.set_state(dcp::v1::JOB_STATE_RUNNING);
    EXPECT_EQ(dcp::v1::OPERATION_CODE_ALREADY_EXISTS, coordinator.ApplyEvent(event).code);
    const auto record = coordinator.GetJob(started.jobId);
    ASSERT_TRUE(record.has_value());
    EXPECT_EQ(dcp::v1::JOB_STATE_SUCCEEDED, record->state);
    EXPECT_EQ("done", record->result.fields().at("value").string_value());
    EXPECT_EQ(2U, record->acceptedEventRevision);
}

TEST(RouteJobCoordinatorTest, StaleWorkerSnapshotFailsBoundJob)
{
    WorkerDirectory directory(std::chrono::milliseconds(10));
    RegisterWorkerRoute(&directory, "worker-a", "instance-a", "model/7");
    RouteJobCoordinator coordinator(&directory, AcceptTask);
    const RouteJobStartResult started = coordinator.StartJob("model/7", "{}");
    ASSERT_EQ(dcp::v1::OPERATION_CODE_OK, started.code);

    std::this_thread::sleep_for(std::chrono::milliseconds(15));
    coordinator.SweepUnavailableWorkers();

    const auto record = coordinator.GetJob(started.jobId);
    ASSERT_TRUE(record.has_value());
    EXPECT_EQ(dcp::v1::JOB_STATE_FAILED, record->state);
    EXPECT_FALSE(record->errorMessage.empty());
}

TEST(RouteJobCoordinatorTest, WorkerGatewayProjectsEventAndFailsJobOnUnregister)
{
    WorkerDirectory directory;
    RegisterWorkerRoute(&directory, "worker-a", "instance-a", "model/7");
    RouteJobCoordinator coordinator(&directory, AcceptTask);
    LegacyRouteResolver legacyResolver(&directory);
    WorkerControlGateway gateway(&directory, &legacyResolver, &coordinator);
    const RouteJobStartResult started = coordinator.StartJob("model/7", "{}");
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
    const auto record = coordinator.GetJob(started.jobId);
    ASSERT_TRUE(record.has_value());
    EXPECT_EQ(dcp::v1::JOB_STATE_FAILED, record->state);
}

TEST(RouteJobCoordinatorTest, CalculateUsesRouteSelectionWithoutCreatingJob)
{
    WorkerDirectory directory;
    RegisterWorkerRoute(&directory, "worker-a", "instance-a", "model/7");
    RouteJobCoordinator coordinator(&directory, AcceptTask, CalculateTask);

    const RouteCalculationResult result = coordinator.Calculate("model/7", "{}");

    ASSERT_EQ(dcp::v1::OPERATION_CODE_OK, result.code);
    EXPECT_EQ("calculated", result.result.fields().at("value").string_value());
    EXPECT_EQ(0U, coordinator.JobCount());
}

}  // namespace
}  // namespace dcp
