/**
 * @file WorkerClientTest.cpp
 * @brief Master Worker v2 同步计算客户端测试
 */

#include <array>
#include <memory>
#include <thread>

#include <brpc/channel.h>
#include <brpc/controller.h>
#include <gtest/gtest.h>

#include "Worker/WorkerClient.h"
#include "support/WorkerTaskTestServer.h"
#include "../../support/AsyncExecution.h"

namespace dcp {

/** @brief 在缓存边界控制交错，不向生产调用暴露淘汰接口 */
class WorkerClientTestPeer
{
public:
    static auto Acquire(WorkerClient& client, const WorkerDispatchTarget& target) { return client.GetChannel(target); }

    static void Evict(WorkerClient& client, const WorkerDispatchTarget& target,
                      const std::shared_ptr<WorkerClient::ChannelEntry>& entry)
    {
        client.RemoveChannel(client.m_impl, target, entry);
    }
};

namespace {

using execution_contract::ExecutionCode;
using execution_contract::ExecutionCommand;

ExecutionCommand Command(std::string payloadJson = "{}")
{
    return {*execution_contract::RouteKey::Parse("model/7"), std::move(payloadJson)};
}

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

    dcp::worker::v2::WorkerExecutionV2Service_Stub stub(entry->channel.get());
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
    const auto result = test::Calculate(*m_client, Target(), Command(R"({"input":1})"));

    EXPECT_EQ(ExecutionCode::kSucceeded, result.Code());
    EXPECT_EQ(R"({"value":"calculated-v2"})", result.ResultJson());
    EXPECT_EQ("calculate-v2-result", result.Message());
    EXPECT_EQ("model/7", m_server.lastRouteKey);
    EXPECT_EQ(R"({"input":1})", m_server.lastPayloadJson);
}

TEST_F(WorkerClientTest, WorkerRejectionKeepsMessageAsDiagnosticOnly)
{
    m_server.calculateV2Success = false;
    m_server.calculateV2Message = "worker capacity exceeded";

    const auto result = test::Calculate(*m_client, Target(), Command());

    EXPECT_EQ(ExecutionCode::kExecutionFailed, result.Code());
    EXPECT_TRUE(result.ResultJson().empty());
    EXPECT_EQ("worker capacity exceeded", result.Message());
}

TEST_F(WorkerClientTest, NewErrorCodeWinsAndConflictingSuccessIsInternal)
{
    m_server.calculateV2Success = false;
    m_server.calculateV2ErrorCode = dcp::worker::v2::WorkerCalculateResponse::TIMEOUT;
    EXPECT_EQ(ExecutionCode::kTimeout, test::Calculate(*m_client, Target(), Command()).Code());

    m_server.calculateV2Success = true;
    EXPECT_EQ(ExecutionCode::kInternal, test::Calculate(*m_client, Target(), Command()).Code());
}

TEST_F(WorkerClientTest, MapsEveryWireErrorCode)
{
    using ProtoResponse = dcp::worker::v2::WorkerCalculateResponse;
    const std::array<std::pair<ProtoResponse::ErrorCode, ExecutionCode>, 7> cases{{
        {ProtoResponse::INSTANCE_MISMATCH, ExecutionCode::kInstanceMismatch},
        {ProtoResponse::INVALID_ARGUMENT, ExecutionCode::kInvalidArgument},
        {ProtoResponse::NOT_FOUND, ExecutionCode::kNotFound},
        {ProtoResponse::UNAVAILABLE, ExecutionCode::kUnavailable},
        {ProtoResponse::EXECUTION_FAILED, ExecutionCode::kExecutionFailed},
        {ProtoResponse::TIMEOUT, ExecutionCode::kTimeout},
        {ProtoResponse::INTERNAL_ERROR, ExecutionCode::kInternal},
    }};
    m_server.calculateV2Success = false;
    for (const auto& [wireCode, executionCode] : cases) {
        m_server.calculateV2ErrorCode = wireCode;
        EXPECT_EQ(executionCode, test::Calculate(*m_client, Target(), Command()).Code());
    }
}

TEST_F(WorkerClientTest, TransportFailureIsNotRetried)
{
    // 服务器端主动置失败：立即返回传输失败，且 max_retry=0 不产生第二次调用
    m_server.dropCalculateV2Response.store(true, std::memory_order_release);

    const auto result = test::Calculate(*m_client, Target(), Command());

    EXPECT_EQ(ExecutionCode::kTransportFailure, result.Code());
    EXPECT_EQ(1U, m_server.calculateV2CallCount.load(std::memory_order_acquire));
}

TEST_F(WorkerClientTest, LimitsAndServerErrorsKeepCachedChannel)
{
    const auto entry = WorkerClientTestPeer::Acquire(*m_client, Target());
    for (const int errorCode : {brpc::ELIMIT, brpc::EOVERCROWDED, brpc::EINTERNAL, brpc::EREQUEST}) {
        m_server.errorCode = errorCode;
        const auto result = test::Calculate(*m_client, Target(), Command());
        EXPECT_EQ(ExecutionCode::kUnavailable, result.Code());
        EXPECT_EQ(entry, WorkerClientTestPeer::Acquire(*m_client, Target()));
    }
    EXPECT_EQ(4U, m_server.calculateV2CallCount.load());
}

TEST_F(WorkerClientTest, TimeoutIsDistinguishedFromTransportFailure)
{
    // 服务器延迟 300ms 回包 > 客户端 100ms 超时：必须归类为 kTimeout 而非连接级失败
    m_server.calculateDelayMs.store(300, std::memory_order_release);

    const auto result = test::Calculate(*m_client, Target(), Command());

    EXPECT_EQ(ExecutionCode::kTimeout, result.Code());
    EXPECT_EQ("model/7", m_server.lastRouteKey);
}

TEST_F(WorkerClientTest, ConnectionRefusedMapsToTransportFailure)
{
    const WorkerDispatchTarget unreachable{"127.0.0.1:1", "instance-a"};

    const auto result = test::Calculate(*m_client, unreachable, Command());

    EXPECT_EQ(ExecutionCode::kTransportFailure, result.Code());
}

TEST_F(WorkerClientTest, EmptyEndpointIsTransportFailure)
{
    EXPECT_EQ(ExecutionCode::kTransportFailure, test::Calculate(*m_client, WorkerDispatchTarget{}, Command()).Code());
}

TEST_F(WorkerClientTest, RemoveChannelByKeyIsIdempotent)
{
    // 未缓存的目标：按 key 移除返回 false 且不抛，计数为 0
    EXPECT_FALSE(m_client->RemoveChannel(Target()));
    EXPECT_EQ(0U, m_client->ChannelCount());

    // 建立缓存后按 key 移除成功；重复移除幂等
    const auto entry = WorkerClientTestPeer::Acquire(*m_client, Target());
    ASSERT_TRUE(entry != nullptr);
    EXPECT_EQ(1U, m_client->ChannelCount());
    EXPECT_TRUE(m_client->RemoveChannel(Target()));
    EXPECT_EQ(0U, m_client->ChannelCount());
    EXPECT_FALSE(m_client->RemoveChannel(Target()));
    EXPECT_EQ(0U, m_client->ChannelCount());
}

TEST_F(WorkerClientTest, LateRemovalOfOldInstanceDoesNotEvictNewInstance)
{
    // 同 endpoint 换新实例：两个身份各有独立缓存条目
    const WorkerDispatchTarget oldTarget{Target().endpoint, "instance-old"};
    const WorkerDispatchTarget newTarget{Target().endpoint, "instance-new"};
    const auto oldEntry = WorkerClientTestPeer::Acquire(*m_client, oldTarget);
    const auto newEntry = WorkerClientTestPeer::Acquire(*m_client, newTarget);
    ASSERT_TRUE(oldEntry != nullptr);
    ASSERT_TRUE(newEntry != nullptr);
    ASSERT_NE(oldEntry, newEntry);
    EXPECT_EQ(2U, m_client->ChannelCount());

    // 旧实例的迟到移除事件按 (endpoint, instanceId) 精确匹配，不得误删新实例
    EXPECT_TRUE(m_client->RemoveChannel(oldTarget));
    EXPECT_EQ(1U, m_client->ChannelCount());
    EXPECT_EQ(newEntry, WorkerClientTestPeer::Acquire(*m_client, newTarget));

    EXPECT_TRUE(m_client->RemoveChannel(newTarget));
    EXPECT_EQ(0U, m_client->ChannelCount());
}

TEST_F(WorkerClientTest, AsyncCallOwnsInputAndSurvivesClientDestruction)
{
    std::promise<void> release;
    m_server.releaseCalculate = release.get_future().share();
    m_client = std::make_unique<WorkerClient>(WorkerClientOptions{100, 5000});
    auto command = Command(R"({"owned":true})");
    auto result = test::StartCalculate(*m_client, Target(), command);
    m_server.enteredCalculate.get_future().wait();
    command.payloadJson.clear();
    EXPECT_TRUE(m_client->RemoveChannel(Target()));
    m_client.reset();
    EXPECT_EQ(std::future_status::timeout, result.wait_for(std::chrono::milliseconds(20)));
    release.set_value();
    EXPECT_TRUE(result.get().IsSucceeded());
    EXPECT_EQ(R"({"owned":true})", m_server.lastPayloadJson);
}

}  // namespace
}  // namespace dcp
