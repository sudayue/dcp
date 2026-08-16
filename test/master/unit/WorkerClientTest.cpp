/**
 * @file WorkerClientTest.cpp
 * @brief Master Worker v2 同步计算客户端测试
 */

#include <memory>

#include <gtest/gtest.h>

#include "Worker/WorkerClient.h"
#include "support/WorkerTaskTestServer.h"

namespace dcp {
namespace {

class WorkerClientTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        ASSERT_TRUE(m_server.Start());
        m_client = std::make_unique<WorkerClient>(WorkerClientOptions{100, 100});
    }

    void TearDown() override
    {
        m_client.reset();
        m_server.Stop();
    }

    WorkerDispatchTarget Target() const { return {m_server.Endpoint(), "instance-a"}; }

    test::WorkerTaskTestServer m_server;
    std::unique_ptr<WorkerClient> m_client;
};

TEST_F(WorkerClientTest, MapsCalculateRequestAndResponse)
{
    const CalculateResult result = m_client->Calculate(Target(), {"model/7", R"({"input":1})"});

    EXPECT_EQ(WorkerCallStatus::kOk, result.status);
    EXPECT_EQ(R"({"value":"calculated-v2"})", result.resultJson);
    EXPECT_EQ("calculate-v2-result", result.message);
    EXPECT_EQ("model/7", m_server.lastRouteKey);
    EXPECT_EQ(R"({"input":1})", m_server.lastPayloadJson);
}

TEST_F(WorkerClientTest, WorkerRejectionKeepsMessageAsDiagnosticOnly)
{
    m_server.calculateV2Success = false;
    m_server.calculateV2Message = "worker capacity exceeded";

    const CalculateResult result = m_client->Calculate(Target(), {"model/7", "{}"});

    EXPECT_EQ(WorkerCallStatus::kRejected, result.status);
    EXPECT_TRUE(result.resultJson.empty());
    EXPECT_EQ("worker capacity exceeded", result.message);
}

TEST_F(WorkerClientTest, TransportFailureIsNotRetried)
{
    m_server.dropCalculateV2Response.store(true, std::memory_order_release);

    const CalculateResult result = m_client->Calculate(Target(), {"model/7", "{}"});

    EXPECT_EQ(WorkerCallStatus::kTransportFailure, result.status);
    EXPECT_EQ(1U, m_server.calculateV2CallCount.load(std::memory_order_acquire));
}

TEST_F(WorkerClientTest, EmptyEndpointIsTransportFailure)
{
    EXPECT_EQ(WorkerCallStatus::kTransportFailure, m_client->Calculate({}, {"model/7", "{}"}).status);
}

}  // namespace
}  // namespace dcp
