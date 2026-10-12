/** @brief 节点到插件v9只读探测的真实RPC合同测试。 */
#include <chrono>
#include <limits>
#include <stdexcept>

#include <brpc/errno.pb.h>
#include <gtest/gtest.h>

#include "execution/PluginClient.h"
#include "support/PluginTestServer.h"

namespace dcp {
namespace {
using namespace std::chrono_literals;
class PluginClientTest : public ::testing::Test
{
protected:
    void SetUp() override { ASSERT_TRUE(m_server.Start()); }
    void TearDown() override { m_server.Stop(); }
    test::PluginTestServer m_server;
};
TEST_F(PluginClientTest, ProbeVerifiesCompleteDescriptionVersionAndRuntimeIdentity)
{
    PluginClient client;
    const auto probe = client.Probe(m_server.Endpoint());
    ASSERT_TRUE(probe.transportSucceeded);
    EXPECT_TRUE(probe.message.empty());
    EXPECT_EQ(probe.descriptor, m_server.descriptor);
    EXPECT_EQ(probe.instanceId, m_server.instanceId);
    EXPECT_EQ(probe.instanceName, m_server.instanceName);
    m_server.wrongVersion = true;
    EXPECT_FALSE(client.Probe(m_server.Endpoint()).message.empty());
    m_server.wrongVersion = false;
    m_server.descriptor.release.pluginId.clear();
    EXPECT_FALSE(client.Probe(m_server.Endpoint()).message.empty());
}
TEST_F(PluginClientTest, ProbeRejectsMalformedInstanceAndDisplayName)
{
    PluginClient client;
    m_server.instanceId = "invalid";
    EXPECT_FALSE(client.Probe(m_server.Endpoint()).message.empty());
    m_server.instanceId = test::kTestInstanceId;
    for (const auto& name : {std::string{}, std::string(129, 'x'), std::string("bad\nname")}) {
        m_server.instanceName = name;
        EXPECT_FALSE(client.Probe(m_server.Endpoint()).message.empty());
    }
}
TEST_F(PluginClientTest, StoppingProbePreservesTransportEvidenceAndRejectsAdmission)
{
    PluginClient client;
    m_server.stopping = true;
    const auto probe = client.Probe(m_server.Endpoint());
    EXPECT_TRUE(probe.transportSucceeded);
    EXPECT_FALSE(probe.message.empty());
}
TEST_F(PluginClientTest, RpcFailureUsesOneAttemptAndTheNextProbeCanRecover)
{
    PluginClient client;
    for (const int error : {brpc::ELIMIT, brpc::EOVERCROWDED, brpc::EINTERNAL, brpc::EREQUEST, brpc::EEOF}) {
        const auto before = m_server.calls.load();
        m_server.rpcError = error;
        const auto probe = client.Probe(m_server.Endpoint());
        EXPECT_FALSE(probe.transportSucceeded);
        EXPECT_FALSE(probe.message.empty());
        EXPECT_EQ(m_server.calls.load(), before + 1);
    }
    m_server.rpcError = 0;
    EXPECT_TRUE(client.Probe(m_server.Endpoint()).message.empty());
}
TEST_F(PluginClientTest, TimeoutAndReplacementDoNotRetainAnExecutionChannel)
{
    PluginClient client(20ms);
    m_server.delayMs = 100;
    EXPECT_FALSE(client.Probe(m_server.Endpoint()).transportSucceeded);
    test::PluginTestServer replacement;
    replacement.instanceId = test::kReplacementInstanceId;
    ASSERT_TRUE(replacement.Start());
    const auto probe = client.Probe(replacement.Endpoint());
    EXPECT_EQ(probe.instanceId, test::kReplacementInstanceId);
    EXPECT_TRUE(probe.message.empty());
    replacement.Stop();
}
TEST_F(PluginClientTest, InvalidEndpointDoesNotSendProbe)
{
    PluginClient client;
    EXPECT_FALSE(client.Probe("not-an-endpoint").message.empty());
    EXPECT_EQ(m_server.calls.load(), 0);
}
TEST(PluginClientTimeoutTest, RejectsNonPositiveAndOverflowProbeTimeouts)
{
    EXPECT_THROW({ PluginClient client(0ms); }, std::invalid_argument);
    EXPECT_THROW({ PluginClient client(-1ms); }, std::invalid_argument);
    EXPECT_THROW(
        { PluginClient client(std::chrono::milliseconds(std::numeric_limits<int>::max()) + 1ms); },
        std::invalid_argument
    );
    EXPECT_NO_THROW(ValidatePluginProbeTimeout(std::chrono::milliseconds(std::numeric_limits<int>::max())));
}
}  // namespace
}  // namespace dcp
