#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>

#include <unistd.h>

#include <brpc/closure_guard.h>
#include <brpc/server.h>
#include <gtest/gtest.h>

#include "Identity/Uuid.h"
#include "Job/JobService.h"
#include "Job/JobRegistry.h"
#include "Plugin/PluginClient.h"
#include "Plugin/PluginDirectory.h"
#include "Plugin/PluginService.h"
#include "Protocol/StructJson.h"
#include "Runtime/RuntimeDb.h"
#include "StandaloneApp.h"
#include "StandaloneWorkerExecution.h"
#include "Worker/WorkerService.h"
#include "Task/TaskService.h"
#include "plugin_runtime.pb.h"
#include "plugins/PluginConstants.h"

namespace dcp {
namespace {

JobState MapToInternalJobState(TaskExecutionState state)
{
    switch (state) {
        case TaskExecutionState::kPending:
            return JobState::kPending;
        case TaskExecutionState::kRunning:
            return JobState::kRunning;
        case TaskExecutionState::kSucceeded:
            return JobState::kSucceeded;
        case TaskExecutionState::kFailed:
            return JobState::kFailed;
        case TaskExecutionState::kUnspecified:
        default:
            return JobState::kPending;
    }
}

TEST(StandaloneWorkerExecutionTest, LocalWorkerSnapshotDoesNotExpire)
{
    JobRegistry registry;
    RuntimeDb runtimeDb(RuntimeDbOptions{"/tmp/dcp_test_standalone_1.db", "standalone"});
    runtimeDb.Initialize(getpid());
    WorkerServiceOptions options;
    options.snapshotTtl = kStandaloneWorkerSnapshotTtl;
    options.firstSnapshotGracePeriod = kStandaloneWorkerSnapshotTtl;
    WorkerService workerService(std::move(options), registry, runtimeDb);
    workerService.RegisterWorker("standalone-local", "standalone-instance");
    WorkerPluginSnapshot snapshot;
    snapshot.endpoint = "standalone-local";
    snapshot.workerInstanceId = "standalone-instance";
    snapshot.revision = 1;
    snapshot.supportedRouteKeys.push_back("model/7");
    snapshot.maxTasks = 4;
    ASSERT_TRUE(workerService.ApplySnapshot(snapshot).IsAccepted());

    std::this_thread::sleep_for(std::chrono::milliseconds(5));

    EXPECT_TRUE(workerService.IsWorkerAvailable("standalone-local", "standalone-instance"));
    const WorkerRouteSelectionResult selection = workerService.SelectWorker("model/7");
    EXPECT_EQ(WorkerRouteSelectionStatus::kReady, selection.status);
    ASSERT_TRUE(selection.target.has_value());
}

TEST(StandaloneWorkerExecutionTest, LocalWorkerJobIsNotFailedBySnapshotTtl)
{
    JobRegistry registry;
    RuntimeDb runtimeDb(RuntimeDbOptions{"/tmp/dcp_test_standalone_2.db", "standalone"});
    runtimeDb.Initialize(getpid());
    WorkerServiceOptions options;
    options.snapshotTtl = kStandaloneWorkerSnapshotTtl;
    options.firstSnapshotGracePeriod = kStandaloneWorkerSnapshotTtl;
    WorkerService workerService(std::move(options), registry, runtimeDb);
    workerService.RegisterWorker("standalone-local", "standalone-instance");
    WorkerPluginSnapshot snapshot;
    snapshot.endpoint = "standalone-local";
    snapshot.workerInstanceId = "standalone-instance";
    snapshot.revision = 1;
    snapshot.supportedRouteKeys.push_back("model/7");
    snapshot.maxTasks = 4;
    ASSERT_TRUE(workerService.ApplySnapshot(snapshot).IsAccepted());
    PluginDirectory pluginDirectory;
    PluginClient pluginClient;
    PluginServiceOptions serviceOptions;
    serviceOptions.probeInterval = std::chrono::milliseconds(60000);
    PluginService pluginService(serviceOptions, pluginDirectory, pluginClient);
    TaskService taskService(TaskServiceOptions{}, pluginService);
    StandaloneWorkerExecution execution(taskService);
    JobService manager(registry, workerService, execution);
    JobRecord record;
    record.jobId = "job-a";
    record.routeKey = "model/7";
    record.workerEndpoint = "standalone-local";
    record.workerInstanceId = "standalone-instance";
    ASSERT_TRUE(registry.CreatePendingJob(record));

    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    manager.SweepUnavailableWorkers();

    const auto current = registry.FindJob("job-a");
    ASSERT_TRUE(current.has_value());
    EXPECT_EQ(JobState::kPending, current->state);
}

class BlockingTerminalPluginService final : public dcp::plugin::v1::PluginRuntimeService
{
public:
    void Handshake(google::protobuf::RpcController*, const dcp::plugin::v1::PluginHandshakeRequest* request,
                   dcp::plugin::v1::PluginHandshakeResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard doneGuard(done);
        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_OK);
        response->set_protocol_version(request->protocol_version());
        response->set_route_key(request->expected_route_key());
        response->set_plugin_version(request->expected_plugin_version());
        response->set_instance_id(request->expected_instance_id());
        response->set_metadata_digest(request->expected_metadata_digest());
    }

    void CalculateExecution(google::protobuf::RpcController*, const dcp::plugin::v1::CalculateExecutionRequest*,
                            dcp::plugin::v1::CalculateExecutionResponse* response,
                            google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard doneGuard(done);
        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_NOT_SUPPORTED);
    }

    void StartExecution(google::protobuf::RpcController*, const dcp::plugin::v1::StartExecutionRequest*,
                        dcp::plugin::v1::StartExecutionResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard doneGuard(done);
        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_OK);
    }

    void GetExecution(google::protobuf::RpcController*, const dcp::plugin::v1::GetExecutionRequest* request,
                      dcp::plugin::v1::GetExecutionResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard doneGuard(done);
        {
            std::unique_lock<std::mutex> lock(m_mutex);
            m_getEntered = true;
            m_condition.notify_all();
            m_condition.wait(lock, [this]() { return m_allowTerminalResponse; });
        }
        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_OK);
        response->set_job_id(request->job_id());
        response->set_state(dcp::plugin::v1::EXECUTION_STATE_SUCCEEDED);
        response->set_progress_percent(100);
    }

    void HealthCheck(google::protobuf::RpcController*, const dcp::plugin::v1::PluginHealthCheckRequest*,
                     dcp::plugin::v1::PluginHealthCheckResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard doneGuard(done);
        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_OK);
    }

    bool WaitForGetExecution()
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        return m_condition.wait_for(lock, std::chrono::seconds(2), [this]() { return m_getEntered; });
    }

    void ReleaseTerminalResponse()
    {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_allowTerminalResponse = true;
        }
        m_condition.notify_all();
    }

private:
    std::mutex m_mutex;
    std::condition_variable m_condition;
    bool m_getEntered = false;
    bool m_allowTerminalResponse = false;
};

TEST(StandaloneWorkerExecutionTest, MapsLocalStartAndCalculateFailures)
{
    PluginDirectory pluginDirectory;
    PluginClient pluginClient;
    PluginServiceOptions serviceOptions;
    serviceOptions.probeInterval = std::chrono::milliseconds(60000);
    PluginService pluginService(serviceOptions, pluginDirectory, pluginClient);
    TaskService taskService(TaskServiceOptions{}, pluginService);
    StandaloneWorkerExecution workerExecution(taskService);
    const WorkerDispatchTarget target{"standalone-local", "standalone-instance"};

    const RouteJobDispatchResult startResult =
        workerExecution.StartTask(StartTaskCommand{target, "job-a", "model/missing", "{}"});
    EXPECT_EQ(dcp::v1::OPERATION_CODE_NOT_FOUND, startResult.code);
    EXPECT_FALSE(startResult.message.empty());

    const RouteCalculationDispatchResult calculationResult =
        workerExecution.CalculateTask(CalculateTaskCommand{target, "model/missing", "{}"});
    EXPECT_EQ(dcp::v1::OPERATION_CODE_NOT_FOUND, calculationResult.code);
    EXPECT_FALSE(calculationResult.message.empty());
    EXPECT_TRUE(calculationResult.result.fields().empty());
}

TEST(StandaloneWorkerExecutionTest, GetTaskMapsMissingLocalTaskFailure)
{
    PluginDirectory pluginDirectory;
    PluginClient pluginClient;
    PluginServiceOptions serviceOptions;
    serviceOptions.probeInterval = std::chrono::milliseconds(60000);
    PluginService pluginService(serviceOptions, pluginDirectory, pluginClient);
    TaskService taskService(TaskServiceOptions{}, pluginService);
    StandaloneWorkerExecution workerExecution(taskService);

    const RefreshTaskResult result = workerExecution.GetTask(
        GetTaskCommand{WorkerDispatchTarget{"standalone-local", "standalone-instance"}, "job-a"});

    EXPECT_FALSE(result.fetched);
    EXPECT_EQ(dcp::v1::OPERATION_CODE_NOT_FOUND, result.code);
    EXPECT_FALSE(result.message.empty());
    EXPECT_EQ(WorkerCallFailureReason::kWorkerRejected, result.failureReason);
    EXPECT_EQ(dcp::v1::JOB_STATE_UNSPECIFIED, result.state);
    EXPECT_EQ(0U, result.progressPercent);
    EXPECT_TRUE(result.result.fields().empty());
}

TEST(StandaloneWorkerExecutionTest, StopDeliversLastTerminalEventBeforeCallbackIsUnbound)
{
    constexpr char kRouteKey[] = "host/1001";
    constexpr char kWorkerEndpoint[] = "standalone-local";
    constexpr char kWorkerInstanceId[] = "standalone-instance";
    BlockingTerminalPluginService fakeRuntime;
    brpc::Server pluginServer;
    ASSERT_EQ(0, pluginServer.AddService(&fakeRuntime, brpc::SERVER_DOESNT_OWN_SERVICE));
    brpc::ServerOptions serverOptions;
    serverOptions.idle_timeout_sec = -1;
    ASSERT_EQ(0, pluginServer.Start("127.0.0.1:0", &serverOptions));

    PluginDirectory pluginDirectory;
    PluginClient pluginClient;
    PluginServiceOptions serviceOptions;
    serviceOptions.probeInterval = std::chrono::milliseconds(60000);
    PluginService pluginService(serviceOptions, pluginDirectory, pluginClient);
    TaskService taskService(TaskServiceOptions{}, pluginService);
    worker::RegisterPluginCommand command;
    command.instanceId = GenerateUuidV4();
    command.rpcEndpoint = "127.0.0.1:" + std::to_string(pluginServer.listen_address().port);
    command.processId = 12345;
    command.protocolVersion = kPluginProtocolVersion;
    command.descriptor.pluginId = 1001;
    command.descriptor.kind = worker::PluginKind::kHost;
    command.descriptor.contractDigest = "standalone-test-digest";
    command.descriptor.capabilities = {"calculate"};
    ASSERT_EQ(RegisterStatus::kRegistered, pluginDirectory.Register(command).status);

    WorkerServiceOptions workerServiceOptions;
    workerServiceOptions.snapshotTtl = kStandaloneWorkerSnapshotTtl;
    workerServiceOptions.firstSnapshotGracePeriod = kStandaloneWorkerSnapshotTtl;
    JobRegistry registry;
    RuntimeDb runtimeDb(RuntimeDbOptions{"/tmp/dcp_test_standalone_3.db", "standalone"});
    runtimeDb.Initialize(getpid());
    WorkerService workerService(std::move(workerServiceOptions), registry, runtimeDb);
    workerService.RegisterWorker(kWorkerEndpoint, kWorkerInstanceId);
    WorkerPluginSnapshot snapshot;
    snapshot.endpoint = kWorkerEndpoint;
    snapshot.workerInstanceId = kWorkerInstanceId;
    snapshot.revision = 1;
    snapshot.supportedRouteKeys.push_back(kRouteKey);
    snapshot.maxTasks = 4;
    ASSERT_TRUE(workerService.ApplySnapshot(snapshot).IsAccepted());
    StandaloneWorkerExecution execution(taskService);
    JobService manager(registry, workerService, execution);
    taskService.SetTaskEventCallback([&manager](const WorkerTaskEvent& event) {
        WorkerJobEvent internalEvent;
        internalEvent.endpoint = "standalone-local";
        internalEvent.workerInstanceId = "standalone-instance";
        internalEvent.jobId = event.jobId;
        internalEvent.revision = event.eventRevision;
        internalEvent.state = MapToInternalJobState(event.state);
        internalEvent.progressPercent = event.progressPercent;
        internalEvent.resultJson = event.result;
        internalEvent.errorMessage = event.errorMessage;
        manager.ApplyEvent(internalEvent);
    });
    const RouteJobStartResult started = manager.StartJob(kRouteKey, "{}");
    ASSERT_EQ(JobEventCode::kOk, started.code);
    const RefreshTaskResult pending =
        execution.GetTask(GetTaskCommand{{kWorkerEndpoint, kWorkerInstanceId}, started.jobId});
    EXPECT_TRUE(pending.fetched);
    EXPECT_EQ(dcp::v1::OPERATION_CODE_OK, pending.code);
    EXPECT_EQ(dcp::v1::JOB_STATE_PENDING, pending.state);
    ASSERT_TRUE(taskService.Start());
    ASSERT_TRUE(fakeRuntime.WaitForGetExecution());

    std::thread stopThread([&taskService]() { taskService.Stop(); });
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    fakeRuntime.ReleaseTerminalResponse();
    stopThread.join();

    const auto record = registry.FindJob(started.jobId);
    ASSERT_TRUE(record.has_value());
    EXPECT_EQ(JobState::kSucceeded, record->state);
    taskService.SetTaskEventCallback({});
    pluginServer.Stop(0);
    pluginServer.Join();
}

}  // namespace
}  // namespace dcp
