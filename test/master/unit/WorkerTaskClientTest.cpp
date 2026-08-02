/**
 * @file WorkerTaskClientTest.cpp
 * @brief WorkerTaskClient 单元测试
 *
 * 使用本地 fake Worker RPC 服务器验证 StartTask/CalculateTask/GetTask 的请求映射与响应解析。
 */

#include <memory>
#include <string>

#include <gtest/gtest.h>

#include "Worker/WorkerTaskClient.h"
#include "support/WorkerTaskTestServer.h"

namespace dcp {
namespace {

class WorkerTaskClientTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        ASSERT_TRUE(m_server.Start());
        WorkerTaskClientOptions options;
        options.connectTimeoutMs = 100;
        options.timeoutMs = 100;
        options.maxRetry = 0;
        options.getTaskTimeoutMs = 100;
        m_client = std::make_unique<WorkerTaskClient>(options);
    }

    void TearDown() override
    {
        m_client.reset();
        m_server.Stop();
    }

    WorkerDispatchTarget Target() const { return {m_server.Endpoint(), "instance-a"}; }

    test::WorkerTaskTestServer m_server;
    std::unique_ptr<WorkerTaskClient> m_client;
};

TEST_F(WorkerTaskClientTest, MapsStartAndCalculateRequestsAndResponses)
{
    const StartTaskResult startResult =
        m_client->StartTask(Target(), StartTaskCommand{"job-a", "model/7", R"({"input":1})"});
    EXPECT_EQ(WorkerCallStatus::kOk, startResult.status);
    EXPECT_EQ("start-result", startResult.message);
    EXPECT_EQ("job-a", m_server.lastJobId);
    EXPECT_EQ("model/7", m_server.lastRouteKey);
    EXPECT_EQ("instance-a", m_server.lastExpectedWorkerInstanceId);

    const CalculateResult calculationResult =
        m_client->CalculateTask(Target(), CalculateCommand{"model/8", R"({"input":2})"});
    EXPECT_EQ(WorkerCallStatus::kOk, calculationResult.status);
    EXPECT_EQ("calculate-result", calculationResult.message);
    EXPECT_FALSE(calculationResult.resultJson.empty());
    EXPECT_EQ("model/8", m_server.lastRouteKey);
    EXPECT_EQ(R"({"input":2})", m_server.lastPayloadJson);
    EXPECT_EQ("instance-a", m_server.lastExpectedWorkerInstanceId);
}

TEST_F(WorkerTaskClientTest, FetchesOnlyValidSuccessfulTaskSnapshots)
{
    const QueryTaskResult fetched = m_client->GetTask(Target(), QueryTaskCommand{"job-a"});
    ASSERT_TRUE(fetched.fetched);
    EXPECT_EQ(WorkerCallStatus::kOk, fetched.status);
    EXPECT_EQ("instance-a", m_server.lastExpectedWorkerInstanceId);
    EXPECT_EQ(JobState::kSucceeded, fetched.state);
    EXPECT_EQ(100U, fetched.progressPercent);
    EXPECT_FALSE(fetched.resultJson.empty());

    m_server.getCode = dcp::v1::OPERATION_CODE_NOT_FOUND;
    const QueryTaskResult notFound = m_client->GetTask(Target(), QueryTaskCommand{"job-b"});
    EXPECT_FALSE(notFound.fetched);
    EXPECT_EQ(WorkerCallStatus::kNotFound, notFound.status);

    m_server.getCode = dcp::v1::OPERATION_CODE_OK;
    m_server.getState = dcp::v1::JOB_STATE_UNSPECIFIED;
    EXPECT_FALSE(m_client->GetTask(Target(), QueryTaskCommand{"job-c"}).fetched);

    m_server.getState = dcp::v1::JOB_STATE_RUNNING;
    m_server.getProgressPercent = 101;
    EXPECT_FALSE(m_client->GetTask(Target(), QueryTaskCommand{"job-d"}).fetched);

    m_server.getProgressPercent = 50;
    m_server.responseJobId = "another-job";
    EXPECT_FALSE(m_client->GetTask(Target(), QueryTaskCommand{"job-e"}).fetched);
}

TEST_F(WorkerTaskClientTest, EmptyEndpointReturnsTransportFailure)
{
    const WorkerDispatchTarget emptyTarget;
    EXPECT_EQ(WorkerCallStatus::kTransportFailure,
              m_client->StartTask(emptyTarget, StartTaskCommand{"job-a", "model/7", "{}"}).status);
    EXPECT_EQ(WorkerCallStatus::kTransportFailure,
              m_client->CalculateTask(emptyTarget, CalculateCommand{"model/7", "{}"}).status);
    const QueryTaskResult queryResult = m_client->GetTask(emptyTarget, QueryTaskCommand{"job-a"});
    EXPECT_FALSE(queryResult.fetched);
    EXPECT_EQ(WorkerCallStatus::kTransportFailure, queryResult.status);
}

TEST_F(WorkerTaskClientTest, MapsInstanceMismatchFailureReason)
{
    m_server.startCode = dcp::v1::OPERATION_CODE_UNAVAILABLE;
    m_server.startFailureReason = dcp::v1::WORKER_FAILURE_REASON_INSTANCE_MISMATCH;
    const StartTaskResult result = m_client->StartTask(Target(), StartTaskCommand{"job-a", "model/7", "{}"});
    EXPECT_EQ(WorkerCallStatus::kInstanceMismatch, result.status);
}

TEST_F(WorkerTaskClientTest, StructuredOperationCodeTakesPriorityOverRejectedReason)
{
    m_server.startFailureReason = dcp::v1::WORKER_FAILURE_REASON_REJECTED;
    m_server.startCode = dcp::v1::OPERATION_CODE_INVALID_ARGUMENT;
    EXPECT_EQ(WorkerCallStatus::kInvalidArgument,
              m_client->StartTask(Target(), StartTaskCommand{"job-a", "model/7", "{}"}).status);

    m_server.getFailureReason = dcp::v1::WORKER_FAILURE_REASON_REJECTED;
    m_server.getCode = dcp::v1::OPERATION_CODE_NOT_FOUND;
    EXPECT_EQ(WorkerCallStatus::kNotFound, m_client->GetTask(Target(), QueryTaskCommand{"job-a"}).status);
}

TEST_F(WorkerTaskClientTest, StartDisablesConfiguredChannelRetry)
{
    WorkerTaskClientOptions options;
    options.connectTimeoutMs = 100;
    options.timeoutMs = 100;
    options.maxRetry = 2;
    options.getTaskTimeoutMs = 100;
    WorkerTaskClient retryingClient(options);

    m_server.dropStartResponse.store(true);
    EXPECT_EQ(WorkerCallStatus::kIndeterminate,
              retryingClient.StartTask(Target(), StartTaskCommand{"job-a", "model/7", "{}"}).status);
    EXPECT_EQ(1U, m_server.startCallCount.load());
}

}  // namespace
}  // namespace dcp
