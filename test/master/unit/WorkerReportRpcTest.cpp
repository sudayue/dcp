/**
 * @file WorkerReportRpcTest.cpp
 * @brief WorkerReportRpc 单元测试
 *
 * 验证 Register/Unregister/Snapshot/JobEvent 协议适配逻辑。
 */

#include <memory>
#include <string>

#include <unistd.h>

#include <gtest/gtest.h>

#include "Job/JobService.h"
#include "Job/JobRegistry.h"
#include "Runtime/RuntimeDb.h"
#include "Worker/WorkerReportRpc.h"
#include "Worker/WorkerService.h"
#include "Worker/WorkerTaskClient.h"
#include "support/WorkerTaskTestServer.h"

namespace dcp {
namespace {

void RegisterRoute(WorkerService& service, const std::string& endpoint = "worker-a")
{
    service.RegisterWorker(endpoint, "instance-a");
    WorkerSnapshot snapshot;
    snapshot.endpoint = endpoint;
    snapshot.workerInstanceId = "instance-a";
    snapshot.revision = 1;
    snapshot.supportedRouteKeys.push_back("model/7");
    snapshot.maxTasks = 4;
    ASSERT_TRUE(service.ApplySnapshot(snapshot).IsAccepted());
}

JobExecutionPort MakePort(WorkerTaskClient& client)
{
    JobExecutionPort port;
    port.startTask = [&client](const WorkerDispatchTarget& target, const StartTaskCommand& cmd) {
        return client.StartTask(target, cmd);
    };
    port.calculate = [&client](const WorkerDispatchTarget& target, const CalculateCommand& cmd) {
        return client.CalculateTask(target, cmd);
    };
    port.getTask = [&client](const WorkerDispatchTarget& target, const QueryTaskCommand& cmd) {
        return client.GetTask(target, cmd);
    };
    return port;
}

TEST(WorkerReportRpcTest, ProjectsEventAndFailsJobOnUnregister)
{
    test::WorkerTaskTestServer taskServer;
    ASSERT_TRUE(taskServer.Start());
    const std::string endpoint = taskServer.Endpoint();
    JobRegistry registry;
    RuntimeDb runtimeDb(RuntimeDbOptions{"/tmp/dcp_test_report_rpc_1.db", "master"});
    runtimeDb.Initialize(getpid());
    WorkerService service({}, registry, runtimeDb);
    RegisterRoute(service, endpoint);
    WorkerTaskClientOptions clientOptions;
    clientOptions.connectTimeoutMs = 100;
    clientOptions.timeoutMs = 100;
    clientOptions.maxRetry = 0;
    WorkerTaskClient taskClient(clientOptions);
    JobService manager(registry, service, MakePort(taskClient));
    WorkerReportRpc rpc(service, manager);
    JobRecord pending;
    pending.jobId = "legacy-event-job";
    pending.routeKey = "model/7";
    pending.workerEndpoint = endpoint;
    pending.workerInstanceId = "instance-a";
    ASSERT_TRUE(registry.CreatePendingJob(pending));

    dcp::v1::ReportJobEventRequest event;
    event.set_endpoint(endpoint);
    event.set_worker_instance_id("instance-a");
    event.set_job_id(pending.jobId);
    event.set_event_revision(1);
    event.set_state(dcp::v1::JOB_STATE_RUNNING);
    dcp::v1::ReportJobEventResponse eventResponse;
    rpc.ReportJobEvent(event, &eventResponse);
    EXPECT_EQ(dcp::v1::OPERATION_CODE_OK, eventResponse.status().code());
    EXPECT_EQ(1U, eventResponse.accepted_revision());

    dcp::v1::UnregisterWorkerRequest unregisterRequest;
    unregisterRequest.set_endpoint(endpoint);
    unregisterRequest.set_worker_instance_id("instance-a");
    dcp::v1::UnregisterWorkerResponse unregisterResponse;
    rpc.UnregisterWorker(unregisterRequest, &unregisterResponse);
    ASSERT_EQ(0, unregisterResponse.code());
    const auto record = manager.GetJob(pending.jobId);
    ASSERT_TRUE(record.has_value());
    EXPECT_EQ(JobState::kFailed, record->state);
    taskServer.Stop();
}

TEST(WorkerReportRpcTest, ReturnsCurrentAcceptedSnapshotRevision)
{
    JobRegistry registry;
    RuntimeDb runtimeDb(RuntimeDbOptions{"/tmp/dcp_test_report_rpc_2.db", "master"});
    runtimeDb.Initialize(getpid());
    WorkerService service({}, registry, runtimeDb);
    WorkerTaskClient taskClient;
    JobService jobService(registry, service, MakePort(taskClient));
    WorkerReportRpc rpc(service, jobService);

    dcp::v1::RegisterWorkerRequest registerRequest;
    registerRequest.set_endpoint("worker-a");
    registerRequest.set_worker_instance_id("instance-a");
    dcp::v1::RegisterWorkerResponse registerResponse;
    rpc.RegisterWorker(registerRequest, &registerResponse);
    ASSERT_EQ(dcp::v1::REGISTER_WORKER_DISPOSITION_ACCEPTED, registerResponse.disposition());

    dcp::v1::ReportWorkerSnapshotRequest request;
    request.set_endpoint("worker-a");
    request.set_worker_instance_id("instance-a");
    request.set_revision(2);
    request.set_max_tasks(4);
    auto* plugin = request.add_plugins();
    plugin->set_instance_id("inst-1");
    plugin->mutable_plugin_descriptor()->set_plugin_id(7);
    plugin->mutable_plugin_descriptor()->set_type(dcp::v1::PLUGIN_TYPE_MODEL);
    plugin->mutable_plugin_descriptor()->mutable_model()->set_algorithm("test");
    plugin->mutable_plugin_descriptor()->mutable_model()->set_model_info_json("{}");
    dcp::v1::ReportWorkerSnapshotResponse response;
    rpc.ReportWorkerSnapshot(request, &response);
    ASSERT_EQ(dcp::v1::OPERATION_CODE_OK, response.status().code());
    ASSERT_EQ(2U, response.accepted_revision());

    request.set_revision(1);
    rpc.ReportWorkerSnapshot(request, &response);
    EXPECT_EQ(dcp::v1::OPERATION_CODE_ALREADY_EXISTS, response.status().code());
    EXPECT_EQ(2U, response.accepted_revision());

    request.set_worker_instance_id("instance-old");
    request.set_revision(9);
    rpc.ReportWorkerSnapshot(request, &response);
    EXPECT_EQ(dcp::v1::OPERATION_CODE_ALREADY_EXISTS, response.status().code());
    EXPECT_EQ(2U, response.accepted_revision());
}

TEST(WorkerReportRpcTest, UnregisteredSnapshotReturnsNotFoundWithoutCreatingSession)
{
    JobRegistry registry;
    RuntimeDb runtimeDb(RuntimeDbOptions{"/tmp/dcp_test_report_rpc_3.db", "master"});
    runtimeDb.Initialize(getpid());
    WorkerService service({}, registry, runtimeDb);
    WorkerTaskClient taskClient;
    JobService jobService(registry, service, MakePort(taskClient));
    WorkerReportRpc rpc(service, jobService);
    dcp::v1::ReportWorkerSnapshotRequest request;
    request.set_endpoint("worker-a");
    request.set_worker_instance_id("instance-a");
    request.set_revision(1);
    request.set_max_tasks(4);
    auto* plugin = request.add_plugins();
    plugin->set_instance_id("inst-1");
    plugin->mutable_plugin_descriptor()->set_plugin_id(7);
    plugin->mutable_plugin_descriptor()->set_type(dcp::v1::PLUGIN_TYPE_MODEL);
    plugin->mutable_plugin_descriptor()->mutable_model()->set_algorithm("test");
    plugin->mutable_plugin_descriptor()->mutable_model()->set_model_info_json("{}");
    dcp::v1::ReportWorkerSnapshotResponse response;

    rpc.ReportWorkerSnapshot(request, &response);

    EXPECT_EQ(dcp::v1::OPERATION_CODE_NOT_FOUND, response.status().code());
    EXPECT_EQ(0U, response.accepted_revision());
    EXPECT_FALSE(service.HasWorker("worker-a"));
}

TEST(WorkerReportRpcTest, InvalidPluginRejectsWholeSnapshotAndKeepsAcceptedRevision)
{
    JobRegistry registry;
    RuntimeDb runtimeDb(RuntimeDbOptions{"/tmp/dcp_test_report_rpc_invalid_plugin.db", "master"});
    runtimeDb.Initialize(getpid());
    WorkerService service({}, registry, runtimeDb);
    WorkerTaskClient taskClient;
    JobService jobService(registry, service, MakePort(taskClient));
    WorkerReportRpc rpc(service, jobService);

    dcp::v1::RegisterWorkerRequest registerRequest;
    registerRequest.set_endpoint("worker-a");
    registerRequest.set_worker_instance_id("instance-a");
    dcp::v1::RegisterWorkerResponse registerResponse;
    rpc.RegisterWorker(registerRequest, &registerResponse);
    ASSERT_EQ(dcp::v1::REGISTER_WORKER_DISPOSITION_ACCEPTED, registerResponse.disposition());

    dcp::v1::ReportWorkerSnapshotRequest validRequest;
    validRequest.set_endpoint("worker-a");
    validRequest.set_worker_instance_id("instance-a");
    validRequest.set_revision(1);
    validRequest.set_max_tasks(4);
    dcp::v1::ReportWorkerSnapshotResponse validResponse;
    rpc.ReportWorkerSnapshot(validRequest, &validResponse);
    ASSERT_EQ(dcp::v1::OPERATION_CODE_OK, validResponse.status().code());

    dcp::v1::ReportWorkerSnapshotRequest invalidRequest = validRequest;
    invalidRequest.set_revision(2);
    invalidRequest.add_plugins()->set_instance_id("invalid-plugin");
    dcp::v1::ReportWorkerSnapshotResponse invalidResponse;
    rpc.ReportWorkerSnapshot(invalidRequest, &invalidResponse);

    EXPECT_EQ(dcp::v1::OPERATION_CODE_INVALID_ARGUMENT, invalidResponse.status().code());
    EXPECT_EQ(1U, invalidResponse.accepted_revision());
    EXPECT_EQ(1U, service.GetAcceptedSnapshotRevision("worker-a"));
}

TEST(WorkerReportRpcTest, UnspecifiedJobEventDoesNotChangePendingProjection)
{
    test::WorkerTaskTestServer taskServer;
    ASSERT_TRUE(taskServer.Start());
    JobRegistry registry;
    RuntimeDb runtimeDb(RuntimeDbOptions{"/tmp/dcp_test_report_rpc_invalid_event.db", "master"});
    runtimeDb.Initialize(getpid());
    WorkerService service({}, registry, runtimeDb);
    RegisterRoute(service, taskServer.Endpoint());
    WorkerTaskClientOptions clientOptions;
    clientOptions.connectTimeoutMs = 100;
    clientOptions.timeoutMs = 100;
    clientOptions.maxRetry = 0;
    WorkerTaskClient taskClient(clientOptions);
    JobService manager(registry, service, MakePort(taskClient));
    WorkerReportRpc rpc(service, manager);
    JobRecord pending;
    pending.jobId = "legacy-invalid-event-job";
    pending.routeKey = "model/7";
    pending.workerEndpoint = taskServer.Endpoint();
    pending.workerInstanceId = "instance-a";
    ASSERT_TRUE(registry.CreatePendingJob(pending));

    dcp::v1::ReportJobEventRequest event;
    event.set_endpoint(taskServer.Endpoint());
    event.set_worker_instance_id("instance-a");
    event.set_job_id(pending.jobId);
    event.set_event_revision(1);
    event.set_state(dcp::v1::JOB_STATE_UNSPECIFIED);
    dcp::v1::ReportJobEventResponse response;
    rpc.ReportJobEvent(event, &response);

    EXPECT_EQ(dcp::v1::OPERATION_CODE_INVALID_ARGUMENT, response.status().code());
    const auto record = registry.FindJob(pending.jobId);
    ASSERT_TRUE(record.has_value());
    EXPECT_EQ(JobState::kPending, record->state);
    taskServer.Stop();
}

TEST(WorkerReportRpcTest, ConditionalRecoveryRegistrationDoesNotReplaceConcurrentInstance)
{
    JobRegistry registry;
    RuntimeDb runtimeDb(RuntimeDbOptions{"/tmp/dcp_test_report_rpc_4.db", "master"});
    runtimeDb.Initialize(getpid());
    WorkerService service({}, registry, runtimeDb);
    WorkerTaskClient taskClient;
    JobService jobService(registry, service, MakePort(taskClient));
    WorkerReportRpc rpc(service, jobService);
    dcp::v1::RegisterWorkerRequest currentRequest;
    currentRequest.set_endpoint("worker-a");
    currentRequest.set_worker_instance_id("instance-b");
    dcp::v1::RegisterWorkerResponse currentResponse;
    rpc.RegisterWorker(currentRequest, &currentResponse);
    ASSERT_EQ(dcp::v1::REGISTER_WORKER_DISPOSITION_ACCEPTED, currentResponse.disposition());

    dcp::v1::RegisterWorkerRequest recoveryRequest;
    recoveryRequest.set_endpoint("worker-a");
    recoveryRequest.set_worker_instance_id("instance-a");
    recoveryRequest.set_only_if_absent(true);
    dcp::v1::RegisterWorkerResponse recoveryResponse;
    rpc.RegisterWorker(recoveryRequest, &recoveryResponse);

    EXPECT_NE(0, recoveryResponse.code());
    EXPECT_EQ(dcp::v1::REGISTER_WORKER_DISPOSITION_ENDPOINT_OCCUPIED, recoveryResponse.disposition());
    EXPECT_TRUE(service.HasWorker("worker-a"));
    WorkerSnapshot staleSnapshot;
    staleSnapshot.endpoint = "worker-a";
    staleSnapshot.workerInstanceId = "instance-a";
    staleSnapshot.revision = 1;
    staleSnapshot.supportedRouteKeys.push_back("model/7");
    staleSnapshot.maxTasks = 4;
    EXPECT_EQ(SnapshotApplyStatus::kInstanceMismatch, service.ApplySnapshot(staleSnapshot).status);
}

TEST(WorkerReportRpcTest, ReplacingWorkerSessionFailsBoundJobs)
{
    test::WorkerTaskTestServer taskServer;
    ASSERT_TRUE(taskServer.Start());
    const std::string endpoint = taskServer.Endpoint();
    JobRegistry registry;
    RuntimeDb runtimeDb(RuntimeDbOptions{"/tmp/dcp_test_report_rpc_5.db", "master"});
    runtimeDb.Initialize(getpid());
    WorkerService service({}, registry, runtimeDb);
    RegisterRoute(service, endpoint);
    WorkerTaskClientOptions clientOptions;
    clientOptions.connectTimeoutMs = 100;
    clientOptions.timeoutMs = 100;
    clientOptions.maxRetry = 0;
    WorkerTaskClient taskClient(clientOptions);
    JobService manager(registry, service, MakePort(taskClient));
    WorkerReportRpc rpc(service, manager);
    JobRecord pending;
    pending.jobId = "legacy-replacement-job";
    pending.routeKey = "model/7";
    pending.workerEndpoint = endpoint;
    pending.workerInstanceId = "instance-a";
    ASSERT_TRUE(registry.CreatePendingJob(pending));

    dcp::v1::RegisterWorkerRequest request;
    request.set_endpoint(endpoint);
    request.set_worker_instance_id("instance-b");
    dcp::v1::RegisterWorkerResponse response;
    rpc.RegisterWorker(request, &response);

    ASSERT_EQ(0, response.code());
    const auto record = manager.GetJob(pending.jobId);
    ASSERT_TRUE(record.has_value());
    EXPECT_EQ(JobState::kFailed, record->state);
    EXPECT_EQ("Worker 实例已替换", record->errorMessage);
    taskServer.Stop();
}

TEST(WorkerReportRpcTest, RejectsUnregisterWithoutInstanceId)
{
    JobRegistry registry;
    RuntimeDb runtimeDb(RuntimeDbOptions{"/tmp/dcp_test_report_rpc_6.db", "master"});
    runtimeDb.Initialize(getpid());
    WorkerService service({}, registry, runtimeDb);
    RegisterRoute(service);
    WorkerTaskClient taskClient;
    JobService jobService(registry, service, MakePort(taskClient));
    WorkerReportRpc rpc(service, jobService);
    dcp::v1::UnregisterWorkerRequest request;
    request.set_endpoint("worker-a");
    dcp::v1::UnregisterWorkerResponse response;

    rpc.UnregisterWorker(request, &response);

    EXPECT_EQ(1001, response.code());
    EXPECT_EQ("缺少 Worker endpoint 或 instance_id", response.message());
    EXPECT_TRUE(service.HasWorker("worker-a"));
}

}  // namespace
}  // namespace dcp
