/**
 * @file WorkerClientTest.cpp
 * @brief Master Worker v2 同步计算客户端测试
 */

#include <memory>
#include <thread>

#include <brpc/controller.h>

#include <gtest/gtest.h>

#include "Worker/WorkerClient.h"
#include "support/WorkerTaskTestServer.h"

namespace dcp {

/** @brief 在缓存边界控制交错，不向生产调用暴露淘汰接口 */
class WorkerClientTestPeer
{
public:
    static auto Acquire(WorkerClient& client, const WorkerDispatchTarget& target) { return client.GetChannel(target); }

    static void Evict(WorkerClient& client, const WorkerDispatchTarget& target,
                      const std::shared_ptr<WorkerClient::ChannelEntry>& entry)
    {
        client.RemoveChannel(target, entry);
    }
};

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

TEST_F(WorkerClientTest, EvictionKeepsBorrowedChannelAliveUntilRpcReturns)
{
    auto entry = WorkerClientTestPeer::Acquire(*m_client, Target());
    ASSERT_NE(nullptr, entry);
    std::weak_ptr<void> lifetime = entry;
    std::thread eviction([&] { WorkerClientTestPeer::Evict(*m_client, Target(), entry); });
    eviction.join();
    ASSERT_FALSE(lifetime.expired());

    dcp::worker::v2::WorkerExecutionV2Service_Stub stub(&entry->channel);
    dcp::worker::v2::WorkerCalculateRequest request;
    request.set_expected_instance_id(Target().workerInstanceId);
    request.set_route_key("model/7");
    request.set_data("{}");
    dcp::worker::v2::WorkerCalculateResponse response;
    brpc::Controller controller;
    controller.set_max_retry(0);
    stub.Calculate(&controller, &request, &response, nullptr);
    EXPECT_FALSE(controller.Failed());
    EXPECT_TRUE(response.success());
    entry.reset();
    EXPECT_TRUE(lifetime.expired());
}

TEST_F(WorkerClientTest, DelayedFailureCannotEvictReplacementChannel)
{
    const auto oldEntry = WorkerClientTestPeer::Acquire(*m_client, Target());
    WorkerClientTestPeer::Evict(*m_client, Target(), oldEntry);
    const auto newEntry = WorkerClientTestPeer::Acquire(*m_client, Target());
    ASSERT_NE(oldEntry, newEntry);
    WorkerClientTestPeer::Evict(*m_client, Target(), oldEntry);
    EXPECT_EQ(newEntry, WorkerClientTestPeer::Acquire(*m_client, Target()));
}

TEST_F(WorkerClientTest, ReusedEndpointHasIndependentInstanceChannels)
{
    const auto oldEntry = WorkerClientTestPeer::Acquire(*m_client, Target());
    const WorkerDispatchTarget replacement{Target().endpoint, "instance-b"};
    const auto newEntry = WorkerClientTestPeer::Acquire(*m_client, replacement);
    ASSERT_NE(oldEntry, newEntry);
    WorkerClientTestPeer::Evict(*m_client, Target(), oldEntry);
    EXPECT_EQ(newEntry, WorkerClientTestPeer::Acquire(*m_client, replacement));
}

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
    // 服务器端主动置失败：立即返回传输失败，且 max_retry=0 不产生第二次调用
    m_server.dropCalculateV2Response.store(true, std::memory_order_release);

    const CalculateResult result = m_client->Calculate(Target(), {"model/7", "{}"});

    EXPECT_EQ(WorkerCallStatus::kTransportFailure, result.status);
    EXPECT_EQ(1U, m_server.calculateV2CallCount.load(std::memory_order_acquire));
}

TEST_F(WorkerClientTest, LimitsAndServerErrorsKeepCachedChannel)
{
    const auto entry = WorkerClientTestPeer::Acquire(*m_client, Target());
    for (const int errorCode : {brpc::ELIMIT, brpc::EOVERCROWDED, brpc::EINTERNAL, brpc::EREQUEST}) {
        m_server.errorCode = errorCode;
        const auto result = m_client->Calculate(Target(), {"model/7", "{}"});
        const auto expected = errorCode == brpc::ELIMIT || errorCode == brpc::EOVERCROWDED
                                  ? WorkerCallStatus::kUnavailable
                                  : WorkerCallStatus::kRejected;
        EXPECT_EQ(expected, result.status);
        EXPECT_EQ(entry, WorkerClientTestPeer::Acquire(*m_client, Target()));
    }
    EXPECT_EQ(4U, m_server.calculateV2CallCount.load());
}

TEST_F(WorkerClientTest, TimeoutIsDistinguishedFromTransportFailure)
{
    // 服务器延迟 300ms 回包 > 客户端 100ms 超时：必须归类为 kTimeout 而非连接级失败
    m_server.calculateDelayMs.store(300, std::memory_order_release);

    const CalculateResult result = m_client->Calculate(Target(), {"model/7", "{}"});

    EXPECT_EQ(WorkerCallStatus::kTimeout, result.status);
    EXPECT_EQ("model/7", m_server.lastRouteKey);
}

TEST_F(WorkerClientTest, ConnectionRefusedMapsToTransportFailure)
{
    const WorkerDispatchTarget unreachable{"127.0.0.1:1", "instance-a"};

    const CalculateResult result = m_client->Calculate(unreachable, {"model/7", "{}"});

    EXPECT_EQ(WorkerCallStatus::kTransportFailure, result.status);
}

TEST_F(WorkerClientTest, EmptyEndpointIsTransportFailure)
{
    EXPECT_EQ(WorkerCallStatus::kTransportFailure, m_client->Calculate({}, {"model/7", "{}"}).status);
}

}  // namespace
}  // namespace dcp
