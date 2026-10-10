/** @brief Worker 到 Plugin 的 v3 真实客户端合同测试。 */
#include <array>
#include <chrono>
#include <future>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>

#include <brpc/errno.pb.h>
#include <gtest/gtest.h>

#include "execution/PluginClient.h"
#include "support/InvocationTestSupport.h"
#include "support/PluginTestServer.h"

namespace dcp {
using dcp::execution_contract::ExecutionFailure;
using dcp::execution_contract::ExecutionSuccess;
namespace {
using execution_contract::ExecutionCode;
using execution_contract::ExecutionOutcome;
using namespace std::chrono_literals;
class PluginClientTest : public ::testing::Test
{
protected:
    void SetUp() override { ASSERT_TRUE(m_server.Start()); }
    void TearDown() override { m_server.Stop(); }
    node_execution::PluginTarget Target() const
    {
        return {m_server.instanceId, m_server.Endpoint(), m_server.descriptor};
    }
    std::future<ExecutionOutcome> Start(PluginClient& client, std::string data = "{}")
    {
        auto promise = std::make_shared<std::promise<ExecutionOutcome>>();
        auto future = promise->get_future();
        client.ExecuteAsync(
            Target(), test::TestInvocation(std::move(data)), std::chrono::steady_clock::now() + 2s,
            [promise](ExecutionOutcome outcome) { promise->set_value(std::move(outcome)); }
        );
        return future;
    }
    test::PluginTestServer m_server;
};
TEST_F(PluginClientTest, ProbeVerifiesCompleteDescriptionVersionAndRuntimeIdentity)
{
    PluginClient client;
    auto probe = client.Probe(m_server.Endpoint());
    ASSERT_TRUE(probe.transportSucceeded);
    EXPECT_TRUE(probe.message.empty());
    EXPECT_EQ(probe.descriptor, m_server.descriptor);
    EXPECT_EQ(probe.instanceId, m_server.instanceId);
    m_server.wrongVersion = true;
    probe = client.Probe(m_server.Endpoint());
    EXPECT_FALSE(probe.message.empty());
    m_server.wrongVersion = false;
    m_server.descriptor.release.pluginId.clear();
    EXPECT_FALSE(client.Probe(m_server.Endpoint()).message.empty());
}
TEST_F(PluginClientTest, BinaryInputAndStructuredAlgorithmFailureRemainSeparate)
{
    PluginClient client;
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
TEST_F(PluginClientTest, EveryStructuredExecutionFailureIsPreserved)
{
    const std::array<ExecutionCode, 6> cases{ExecutionCode::kInvalidArgument, ExecutionCode::kNotFound,
                                             ExecutionCode::kUnavailable,     ExecutionCode::kExecutionFailed,
                                             ExecutionCode::kTimeout,         ExecutionCode::kInternal};
    PluginClient client;
    for (auto code : cases) {
        m_server.code = code;
        EXPECT_EQ(Start(client).get().Code(), code);
    }
}
TEST_F(PluginClientTest, CapacityAndRpcFailuresUseSingleAttemptAndCorrectCachePolicy)
{
    PluginClient client;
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
TEST_F(PluginClientTest, TimeoutKeepsChannelAndMarksAlgorithmUncertainty)
{
    PluginClient client({100, 20});
    m_server.delayMs = 100;
    const auto outcome = Start(client).get();
    EXPECT_EQ(outcome.Code(), ExecutionCode::kTimeout);
    EXPECT_TRUE(outcome.ExecutionMayContinue());
    EXPECT_EQ(m_server.calls.load(), 1);
    EXPECT_EQ(client.ChannelCount(), 1U);
}
TEST_F(PluginClientTest, ConflictingReceiptIsRejectedAndOldRemovalCannotEvictNewInstance)
{
    PluginClient client;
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
TEST_F(PluginClientTest, RequestAndChannelSurviveClientDestructionAndReturnOnlyOnce)
{
    auto client = std::make_unique<PluginClient>();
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
TEST_F(PluginClientTest, InvalidTargetAndExpiredDeadlineAreRejectedBeforeSending)
{
    PluginClient client;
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
}  // namespace
TEST_F(PluginClientTest, RetirementDuringChannelCreationCannotRepopulateCache)
{
    std::atomic<int> checks{0};
    PluginClientOptions options;
    options.isCurrent = [&](const node_execution::RuntimeToken&) { return ++checks == 1; };
    PluginClient client(options);
    const auto result = Start(client).get();
    EXPECT_EQ(result.Code(), ExecutionCode::kTransportFailure);
    EXPECT_EQ(checks.load(), 2);
    EXPECT_EQ(client.ChannelCount(), 0U);
    EXPECT_EQ(m_server.calls.load(), 0);
}

TEST(PluginClientOptionsTest, RejectsNonPositiveAndOverflowTimeouts)
{
    PluginClientOptions options;
    options.connectTimeoutMs = 0;
    EXPECT_THROW({ PluginClient client(options); }, std::invalid_argument);
    options = {};
    options.rpcTimeoutMs = -1;
    EXPECT_THROW({ PluginClient client(options); }, std::invalid_argument);
    options = {};
    options.probeTimeout = std::chrono::milliseconds(std::numeric_limits<int>::max()) + std::chrono::milliseconds(1);
    EXPECT_THROW({ PluginClient client(options); }, std::invalid_argument);
}

}  // namespace dcp
