#include <memory>
#include <string>

#include <brpc/closure_guard.h>
#include <brpc/server.h>
#include <gtest/gtest.h>

#include "Scheduler/WorkerChannelPool.h"
#include "Worker/WorkerClient.h"
#include "worker_execution.pb.h"

namespace dcp {
namespace {

class FakeWorkerExecutionService final : public dcp::v1::WorkerExecutionService
{
public:
    void StartTask(google::protobuf::RpcController*, const dcp::v1::StartTaskRequest* request,
                   dcp::v1::StartTaskResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard doneGuard(done);
        lastJobId = request->job_id();
        lastRouteKey = request->route_key();
        lastPayloadJson = request->payload_json();
        lastExpectedWorkerInstanceId = request->expected_worker_instance_id();
        response->mutable_status()->set_code(startCode);
        response->mutable_status()->set_message("start-result");
    }

    void CalculateTask(google::protobuf::RpcController*, const dcp::v1::CalculateTaskRequest* request,
                       dcp::v1::CalculateTaskResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard doneGuard(done);
        lastRouteKey = request->route_key();
        lastPayloadJson = request->payload_json();
        lastExpectedWorkerInstanceId = request->expected_worker_instance_id();
        response->mutable_status()->set_code(calculateCode);
        response->mutable_status()->set_message("calculate-result");
        (*response->mutable_result()->mutable_fields())["value"].set_string_value("calculated");
    }

    void GetTask(google::protobuf::RpcController*, const dcp::v1::GetTaskRequest* request,
                 dcp::v1::GetTaskResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard doneGuard(done);
        lastJobId = request->job_id();
        lastExpectedWorkerInstanceId = request->expected_worker_instance_id();
        response->mutable_status()->set_code(getCode);
        response->mutable_status()->set_message("get-result");
        response->set_job_id(responseJobId.empty() ? request->job_id() : responseJobId);
        response->set_state(getState);
        response->set_progress_percent(getProgressPercent);
        (*response->mutable_result()->mutable_fields())["value"].set_string_value("done");
        response->set_error_message(getErrorMessage);
    }

    dcp::v1::OperationCode startCode = dcp::v1::OPERATION_CODE_OK;
    dcp::v1::OperationCode calculateCode = dcp::v1::OPERATION_CODE_OK;
    dcp::v1::OperationCode getCode = dcp::v1::OPERATION_CODE_OK;
    dcp::v1::JobState getState = dcp::v1::JOB_STATE_SUCCEEDED;
    std::uint32_t getProgressPercent = 100;
    std::string getErrorMessage;
    std::string responseJobId;
    std::string lastJobId;
    std::string lastRouteKey;
    std::string lastPayloadJson;
    std::string lastExpectedWorkerInstanceId;
};

class WorkerClientTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        ASSERT_EQ(0, m_server.AddService(&m_service, brpc::SERVER_DOESNT_OWN_SERVICE));
        brpc::ServerOptions serverOptions;
        serverOptions.idle_timeout_sec = -1;
        ASSERT_EQ(0, m_server.Start("127.0.0.1:0", &serverOptions));

        WorkerChannelOptions channelOptions;
        channelOptions.connectTimeoutMs = 100;
        channelOptions.timeoutMs = 100;
        channelOptions.maxRetry = 0;
        m_channelPool = std::make_unique<WorkerChannelPool>(channelOptions);
        WorkerClientOptions clientOptions;
        clientOptions.getTaskTimeoutMs = 100;
        m_client = std::make_unique<WorkerClient>(*m_channelPool, clientOptions);
    }

    void TearDown() override
    {
        m_client.reset();
        m_channelPool.reset();
        m_server.Stop(0);
        m_server.Join();
    }

    WorkerDispatchTarget Target() const
    {
        return {"127.0.0.1:" + std::to_string(m_server.listen_address().port), "instance-a"};
    }

    FakeWorkerExecutionService m_service;
    brpc::Server m_server;
    std::unique_ptr<WorkerChannelPool> m_channelPool;
    std::unique_ptr<WorkerClient> m_client;
};

TEST_F(WorkerClientTest, MapsStartAndCalculateRequestsAndResponses)
{
    const RouteJobDispatchResult startResult =
        m_client->StartTask(StartTaskCommand{Target(), "job-a", "model/7", R"({"input":1})"});
    EXPECT_EQ(dcp::v1::OPERATION_CODE_OK, startResult.code);
    EXPECT_EQ("start-result", startResult.message);
    EXPECT_EQ("job-a", m_service.lastJobId);
    EXPECT_EQ("model/7", m_service.lastRouteKey);
    EXPECT_EQ("instance-a", m_service.lastExpectedWorkerInstanceId);

    const RouteCalculationDispatchResult calculationResult =
        m_client->CalculateTask(CalculateTaskCommand{Target(), "model/8", R"({"input":2})"});
    EXPECT_EQ(dcp::v1::OPERATION_CODE_OK, calculationResult.code);
    EXPECT_EQ("calculate-result", calculationResult.message);
    EXPECT_EQ("calculated", calculationResult.result.fields().at("value").string_value());
    EXPECT_EQ("model/8", m_service.lastRouteKey);
    EXPECT_EQ(R"({"input":2})", m_service.lastPayloadJson);
    EXPECT_EQ("instance-a", m_service.lastExpectedWorkerInstanceId);
}

TEST_F(WorkerClientTest, FetchesOnlyValidSuccessfulTaskSnapshots)
{
    const RefreshTaskResult fetched = m_client->GetTask(GetTaskCommand{Target(), "job-a"});
    ASSERT_TRUE(fetched.fetched);
    EXPECT_EQ(dcp::v1::OPERATION_CODE_OK, fetched.code);
    EXPECT_EQ("instance-a", m_service.lastExpectedWorkerInstanceId);
    EXPECT_EQ(dcp::v1::JOB_STATE_SUCCEEDED, fetched.state);
    EXPECT_EQ(100U, fetched.progressPercent);
    EXPECT_EQ("done", fetched.result.fields().at("value").string_value());

    m_service.getCode = dcp::v1::OPERATION_CODE_NOT_FOUND;
    const RefreshTaskResult notFound = m_client->GetTask(GetTaskCommand{Target(), "job-b"});
    EXPECT_FALSE(notFound.fetched);
    EXPECT_EQ(dcp::v1::OPERATION_CODE_NOT_FOUND, notFound.code);

    m_service.getCode = dcp::v1::OPERATION_CODE_OK;
    m_service.getState = dcp::v1::JOB_STATE_UNSPECIFIED;
    EXPECT_FALSE(m_client->GetTask(GetTaskCommand{Target(), "job-c"}).fetched);

    m_service.getState = dcp::v1::JOB_STATE_RUNNING;
    m_service.getProgressPercent = 101;
    EXPECT_FALSE(m_client->GetTask(GetTaskCommand{Target(), "job-d"}).fetched);

    m_service.getProgressPercent = 50;
    m_service.responseJobId = "another-job";
    EXPECT_FALSE(m_client->GetTask(GetTaskCommand{Target(), "job-e"}).fetched);
}

TEST_F(WorkerClientTest, EmptyEndpointReturnsExistingFailureDefaults)
{
    const WorkerDispatchTarget emptyTarget;
    EXPECT_EQ(dcp::v1::OPERATION_CODE_UNAVAILABLE,
              m_client->StartTask(StartTaskCommand{emptyTarget, "job-a", "model/7", "{}"}).code);
    EXPECT_EQ(dcp::v1::OPERATION_CODE_UNAVAILABLE,
              m_client->CalculateTask(CalculateTaskCommand{emptyTarget, "model/7", "{}"}).code);
    const RefreshTaskResult refreshResult = m_client->GetTask(GetTaskCommand{emptyTarget, "job-a"});
    EXPECT_FALSE(refreshResult.fetched);
    EXPECT_EQ(dcp::v1::JOB_STATE_UNSPECIFIED, refreshResult.state);
}

}  // namespace
}  // namespace dcp
