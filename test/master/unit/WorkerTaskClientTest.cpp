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
    const RouteJobDispatchResult startResult =
        m_client->StartTask(StartTaskCommand{Target(), "job-a", "model/7", R"({"input":1})"});
    EXPECT_EQ(dcp::v1::OPERATION_CODE_OK, startResult.code);
    EXPECT_EQ("start-result", startResult.message);
    EXPECT_EQ("job-a", m_server.lastJobId);
    EXPECT_EQ("model/7", m_server.lastRouteKey);
    EXPECT_EQ("instance-a", m_server.lastExpectedWorkerInstanceId);

    const RouteCalculationDispatchResult calculationResult =
        m_client->CalculateTask(CalculateTaskCommand{Target(), "model/8", R"({"input":2})"});
    EXPECT_EQ(dcp::v1::OPERATION_CODE_OK, calculationResult.code);
    EXPECT_EQ("calculate-result", calculationResult.message);
    EXPECT_EQ("calculated", calculationResult.result.fields().at("value").string_value());
    EXPECT_EQ("model/8", m_server.lastRouteKey);
    EXPECT_EQ(R"({"input":2})", m_server.lastPayloadJson);
    EXPECT_EQ("instance-a", m_server.lastExpectedWorkerInstanceId);
}

TEST_F(WorkerTaskClientTest, FetchesOnlyValidSuccessfulTaskSnapshots)
{
    const RefreshTaskResult fetched = m_client->GetTask(GetTaskCommand{Target(), "job-a"});
    ASSERT_TRUE(fetched.fetched);
    EXPECT_EQ(dcp::v1::OPERATION_CODE_OK, fetched.code);
    EXPECT_EQ("instance-a", m_server.lastExpectedWorkerInstanceId);
    EXPECT_EQ(dcp::v1::JOB_STATE_SUCCEEDED, fetched.state);
    EXPECT_EQ(100U, fetched.progressPercent);
    EXPECT_EQ("done", fetched.result.fields().at("value").string_value());

    m_server.getCode = dcp::v1::OPERATION_CODE_NOT_FOUND;
    const RefreshTaskResult notFound = m_client->GetTask(GetTaskCommand{Target(), "job-b"});
    EXPECT_FALSE(notFound.fetched);
    EXPECT_EQ(dcp::v1::OPERATION_CODE_NOT_FOUND, notFound.code);

    m_server.getCode = dcp::v1::OPERATION_CODE_OK;
    m_server.getState = dcp::v1::JOB_STATE_UNSPECIFIED;
    EXPECT_FALSE(m_client->GetTask(GetTaskCommand{Target(), "job-c"}).fetched);

    m_server.getState = dcp::v1::JOB_STATE_RUNNING;
    m_server.getProgressPercent = 101;
    EXPECT_FALSE(m_client->GetTask(GetTaskCommand{Target(), "job-d"}).fetched);

    m_server.getProgressPercent = 50;
    m_server.responseJobId = "another-job";
    EXPECT_FALSE(m_client->GetTask(GetTaskCommand{Target(), "job-e"}).fetched);
}

TEST_F(WorkerTaskClientTest, EmptyEndpointReturnsFailureDefaults)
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

TEST_F(WorkerTaskClientTest, MapsInstanceMismatchFailureReason)
{
    m_server.startCode = dcp::v1::OPERATION_CODE_UNAVAILABLE;
    m_server.startFailureReason = dcp::v1::WORKER_FAILURE_REASON_INSTANCE_MISMATCH;
    const RouteJobDispatchResult result =
        m_client->StartTask(StartTaskCommand{Target(), "job-a", "model/7", "{}"});
    EXPECT_EQ(dcp::v1::OPERATION_CODE_UNAVAILABLE, result.code);
    EXPECT_EQ(WorkerCallFailureReason::kInstanceMismatch, result.failureReason);
}

}  // namespace
}  // namespace dcp
