/** @brief Worker 到 Plugin 的 v3 真实客户端合同测试。 */
#include <array>
#include <chrono>
#include <future>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>

#include <brpc/channel.h>
#include <brpc/errno.pb.h>
#include <gtest/gtest.h>

#include "job/NodeExecutionClient.h"
#include "support/InvocationTestSupport.h"
#include "support/WorkerTaskTestServer.h"

namespace dcp {
using dcp::execution_contract::ExecutionFailure;
using dcp::execution_contract::ExecutionSuccess;

/** @brief 在缓存边界控制交错，不向生产调用暴露淘汰接口 */
class NodeExecutionClientTestPeer
{
public:
    static auto Acquire(NodeExecutionClient& client, const NodeDispatchTarget& target)
    {
        return client.GetChannel(target);
    }

    static void Evict(
        NodeExecutionClient& client, const NodeDispatchTarget& target,
        const std::shared_ptr<NodeExecutionClient::ChannelEntry>& entry
    )
    {
        client.RemoveChannel(client.m_impl, target, entry);
    }
};

namespace {
using execution_contract::ExecutionCode;
using execution_contract::ExecutionOutcome;
using namespace std::chrono_literals;
class NodeExecutionClientTest : public ::testing::Test
{
protected:
    void SetUp() override { ASSERT_TRUE(m_server.Start()); }
    void TearDown() override { m_server.Stop(); }
    NodeDispatchTarget Target() const
    {
        return {
            m_server.Endpoint(), m_server.instanceId, m_server.descriptor, m_server.instanceId, m_server.Endpoint()
        };
    }
    std::future<ExecutionOutcome> Start(NodeExecutionClient& client, std::string data = "{}")
    {
        auto promise = std::make_shared<std::promise<ExecutionOutcome>>();
        auto future = promise->get_future();
        client.ExecuteAsync(
            Target(), test::TestInvocation(std::move(data)), std::chrono::steady_clock::now() + 2s,
            [promise](ExecutionOutcome outcome) { promise->set_value(std::move(outcome)); }
        );
        return future;
    }
    test::WorkerTaskTestServer m_server;
};
TEST_F(NodeExecutionClientTest, EvictionPreservesBorrowedChannelAndLateFailureCannotEvictReplacement)
{
    NodeExecutionClient client;
    auto old = NodeExecutionClientTestPeer::Acquire(client, Target());
    ASSERT_NE(old, nullptr);
    std::weak_ptr<void> lifetime = old;
    NodeExecutionClientTestPeer::Evict(client, Target(), old);
    EXPECT_FALSE(lifetime.expired());
    auto replacement = NodeExecutionClientTestPeer::Acquire(client, Target());
    ASSERT_NE(old, replacement);
    NodeExecutionClientTestPeer::Evict(client, Target(), old);
    EXPECT_EQ(replacement, NodeExecutionClientTestPeer::Acquire(client, Target()));
    node::v7::NodeExecutionService_Stub stub(old->channel.get());
    execution::v7::ExecuteRequest request;
    protocol::v7::WriteInvocation(test::TestInvocation(), m_server.instanceId, &request);
    execution::v7::ExecuteResponse response;
    brpc::Controller controller;
    controller.set_max_retry(0);
    stub.Execute(&controller, &request, &response, nullptr);
    EXPECT_FALSE(controller.Failed());
    EXPECT_TRUE(response.has_result());
    old.reset();
    EXPECT_TRUE(lifetime.expired());
}
TEST_F(NodeExecutionClientTest, BinaryInputAndStructuredAlgorithmFailureRemainSeparate)
{
    NodeExecutionClient client;
    const std::string bytes("a\0z", 3);
    const auto success = Start(client, bytes).get();
    EXPECT_TRUE(success.IsSucceeded());
    EXPECT_EQ(std::get<ExecutionSuccess>(success.value).result.InlineData(), bytes);
    EXPECT_EQ(std::get<ExecutionSuccess>(success.value).result.Schema().id, "echo.output");
    m_server.code = ExecutionCode::kExecutionFailed;
    m_server.diagnostics = "原算法诊断";
    m_server.externalCode = 17;
    const auto failure = Start(client).get();
    EXPECT_EQ(failure.Code(), ExecutionCode::kExecutionFailed);
    EXPECT_FALSE(failure.IsSucceeded());
    EXPECT_EQ(std::get<ExecutionFailure>(failure.value).diagnostics, "原算法诊断");
    EXPECT_EQ(std::get<ExecutionFailure>(failure.value).externalCode, 17);
}

TEST_F(NodeExecutionClientTest, AnotherValidPluginReceiptCannotSatisfyPinnedDestination)
{
    NodeExecutionClient client;
    auto target = Target();
    target.pluginInstanceId = "aaaaaaaa-aaaa-4aaa-8aaa-aaaaaaaaaaaa";
    std::promise<ExecutionOutcome> completion;
    auto result = completion.get_future();
    client.ExecuteAsync(
        target, test::TestInvocation(), std::chrono::steady_clock::now() + 2s,
        [&completion](ExecutionOutcome outcome) { completion.set_value(std::move(outcome)); }
    );
    const auto outcome = result.get();
    EXPECT_EQ(outcome.Code(), ExecutionCode::kInstanceMismatch);
    EXPECT_TRUE(outcome.ExecutionMayContinue());
    EXPECT_EQ(m_server.calls.load(), 1);
}
TEST_F(NodeExecutionClientTest, EveryStructuredExecutionFailureIsPreserved)
{
    const std::array<ExecutionCode, 6> cases{ExecutionCode::kInvalidArgument, ExecutionCode::kNotFound,
                                             ExecutionCode::kUnavailable,     ExecutionCode::kExecutionFailed,
                                             ExecutionCode::kTimeout,         ExecutionCode::kInternal};
    NodeExecutionClient client;
    for (auto code : cases) {
        m_server.code = code;
        EXPECT_EQ(Start(client).get().Code(), code);
    }
}
TEST_F(NodeExecutionClientTest, CapacityAndRpcFailuresUseSingleAttemptAndCorrectCachePolicy)
{
    NodeExecutionClient client;
    for (int error : {brpc::ELIMIT, brpc::EOVERCROWDED}) {
        m_server.rpcError = error;
        EXPECT_EQ(Start(client).get().Code(), ExecutionCode::kUnavailable);
        EXPECT_EQ(client.ChannelCount(), 1U);
    }
    m_server.rpcError = brpc::EINTERNAL;
    const auto internal = Start(client).get();
    EXPECT_EQ(internal.Code(), ExecutionCode::kInternal);
    EXPECT_TRUE(internal.ExecutionMayContinue());
    EXPECT_EQ(client.ChannelCount(), 1U);
    m_server.rpcError = brpc::EREQUEST;
    const auto rejected = Start(client).get();
    EXPECT_EQ(rejected.Code(), ExecutionCode::kInvalidArgument);
    EXPECT_FALSE(rejected.ExecutionMayContinue());
    EXPECT_EQ(client.ChannelCount(), 1U);
    m_server.rpcError = brpc::EEOF;
    const auto failure = Start(client).get();
    EXPECT_EQ(failure.Code(), ExecutionCode::kTransportFailure);
    EXPECT_TRUE(failure.ExecutionMayContinue());
    EXPECT_EQ(client.ChannelCount(), 0U);
    EXPECT_EQ(m_server.calls.load(), 5);
}
TEST_F(NodeExecutionClientTest, TimeoutKeepsChannelAndMarksAlgorithmUncertainty)
{
    NodeExecutionClient client({100, 20});
    m_server.delayMs = 100;
    const auto outcome = Start(client).get();
    EXPECT_EQ(outcome.Code(), ExecutionCode::kTimeout);
    EXPECT_TRUE(outcome.ExecutionMayContinue());
    EXPECT_EQ(m_server.calls.load(), 1);
    EXPECT_EQ(client.ChannelCount(), 1U);
}
TEST_F(NodeExecutionClientTest, ConflictingReceiptIsRejectedAndOldRemovalCannotEvictNewInstance)
{
    NodeExecutionClient client;
    const auto original = Target();
    EXPECT_TRUE(Start(client).get().IsSucceeded());
    m_server.instanceId = test::kReplacementInstanceId;
    EXPECT_TRUE(Start(client).get().IsSucceeded());
    EXPECT_EQ(client.ChannelCount(), 2U);
    EXPECT_TRUE(client.RemoveChannel(original));
    EXPECT_FALSE(client.RemoveChannel(original));
    EXPECT_EQ(client.ChannelCount(), 1U);
    m_server.wrongRequestId = true;
    const auto malformed = Start(client).get();
    EXPECT_EQ(malformed.Code(), ExecutionCode::kInternal);
    EXPECT_TRUE(malformed.ExecutionMayContinue());
}
TEST_F(NodeExecutionClientTest, RequestAndChannelSurviveClientDestructionAndReturnOnlyOnce)
{
    auto client = std::make_unique<NodeExecutionClient>();
    std::promise<void> release;
    m_server.release = release.get_future().share();
    auto entered = m_server.entered.get_future();
    auto result = Start(*client, std::string("owned\0input", 11));
    ASSERT_EQ(entered.wait_for(1s), std::future_status::ready);
    client.reset();
    release.set_value();
    EXPECT_EQ(std::get<ExecutionSuccess>(result.get().value).result.InlineData(), std::string("owned\0input", 11));
    EXPECT_EQ(m_server.calls.load(), 1);
}
TEST_F(NodeExecutionClientTest, InvalidTargetAndExpiredDeadlineAreRejectedBeforeSending)
{
    NodeExecutionClient client;
    auto invocation = test::TestInvocation();
    auto target = Target();
    target.descriptor.release.packageDigest.assign(64, 'b');
    std::promise<ExecutionOutcome> result;
    client.ExecuteAsync(
        target, dcp::test::CloneInvocation(invocation), std::chrono::steady_clock::now() + 1s,
        [&](ExecutionOutcome outcome) { result.set_value(std::move(outcome)); }
    );
    const auto refused = result.get_future().get();
    EXPECT_EQ(refused.Code(), ExecutionCode::kNotFound);
    EXPECT_TRUE(refused.WasNotStarted());
    EXPECT_EQ(m_server.calls.load(), 0);
    std::promise<ExecutionOutcome> expired;
    client.ExecuteAsync(
        Target(), dcp::test::CloneInvocation(invocation), std::chrono::steady_clock::now() - 1ms,
        [&](ExecutionOutcome outcome) { expired.set_value(std::move(outcome)); }
    );
    const auto timeout = expired.get_future().get();
    EXPECT_EQ(timeout.Code(), ExecutionCode::kTimeout);
    EXPECT_TRUE(timeout.WasNotStarted());
    EXPECT_EQ(m_server.calls.load(), 0);
}
TEST(NodeExecutionClientOptionsTest, RejectsInvalidTimeoutsBeforeDispatch)
{
    NodeExecutionClientOptions options;
    options.connectTimeoutMs = 0;
    EXPECT_THROW({ NodeExecutionClient client(options); }, std::invalid_argument);
    options = {};
    options.timeoutMs = -1;
    EXPECT_THROW({ NodeExecutionClient client(options); }, std::invalid_argument);
}

}  // namespace
}  // namespace dcp
