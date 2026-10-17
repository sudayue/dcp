#include "support/PluginCapabilitiesTestSupport.h"
/**
 * @file PluginRegistrationClientTest.cpp
 * @brief Plugin v11 注册与 Heartbeat 客户端集成测试
 */

#include <stdexcept>
#include <string>

#include <brpc/closure_guard.h>
#include <brpc/server.h>
#include <gtest/gtest.h>

#include "contracts/PluginContract.h"
#include "plugin_registration_service.pb.h"
#include "plugins/framework/registration/PluginRegistrationClient.h"

namespace dcp {
namespace {

class RegistrationServiceFake final : public dcp::node::v11::PluginRegistrationService
{
public:
    void RegisterPlugin(
        google::protobuf::RpcController* /*controller*/, const dcp::common::v11::PluginInstanceAdvertisement* request,
        dcp::common::v11::RegisterPluginResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard doneGuard(done);
        lastRegisterRequest.CopyFrom(*request);
        ++registerCalls;

        response->set_success(registerSuccess);
        response->set_message(registerMessage);
    }

    void PluginHeartbeat(
        google::protobuf::RpcController* /*controller*/, const dcp::common::v11::PluginHeartbeatRequest* request,
        dcp::common::v11::PluginHeartbeatResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard doneGuard(done);
        lastHeartbeatRequest.CopyFrom(*request);

        response->set_registered(heartbeatRegistered);
    }

    dcp::common::v11::PluginInstanceAdvertisement lastRegisterRequest;
    dcp::common::v11::PluginHeartbeatRequest lastHeartbeatRequest;
    int registerCalls = 0;
    bool registerSuccess = true;
    std::string registerMessage = "注册成功";
    bool heartbeatRegistered = true;
};

class RegistrationServer final
{
public:
    ~RegistrationServer() { Stop(); }

    bool Start(RegistrationServiceFake* service)
    {
        if (m_server.AddService(service, brpc::SERVER_DOESNT_OWN_SERVICE) != 0) {
            return false;
        }
        brpc::ServerOptions options;
        options.idle_timeout_sec = -1;
        return m_server.Start("127.0.0.1:0", &options) == 0;
    }

    void Stop()
    {
        if (m_server.IsRunning()) {
            m_server.Stop(0);
            m_server.Join();
        }
    }

    std::string Endpoint() const { return "127.0.0.1:" + std::to_string(m_server.listen_address().port); }

private:
    brpc::Server m_server;
};

PluginDefinition MakePluginDefinition()
{
    PluginDefinition descriptor;
    descriptor.release.pluginId = "model.bellhop";
    descriptor.displayName = "Bellhop 声场模型";
    descriptor.release.version = "1.5";
    descriptor.release.packageDigest.assign(64, 'a');
    descriptor.operations = {{"model.invoke", PayloadEncoding::kJson, PayloadEncoding::kJson}};
    return descriptor;
}

TEST(PluginRegistrationClientTest, RegisterSendsExactReleaseOperationCapacityAndProcessIdentity)
{
    RegistrationServiceFake service;
    RegistrationServer server;
    ASSERT_TRUE(server.Start(&service));
    const PluginRegistrationClientOptions client{server.Endpoint(), 1000};

    auto instance = PluginInstanceAdvertisement{
        "123e4567-e89b-42d3-a456-426614174000",
        "127.0.0.1:9200",
        "bellhop-1",
        {MakePluginDefinition(), test::EnabledCapabilities(MakePluginDefinition())}
    };
    const auto transport = PreparePluginRegistration(client, instance);
    instance.instanceName = "原值已改变";
    instance.advertisement.definition.release.packageDigest.assign(64, 'b');
    const auto result = transport.registerPlugin();
    ASSERT_TRUE(transport.registerPlugin().accepted);

    ASSERT_TRUE(result.transportSucceeded);
    EXPECT_TRUE(result.accepted);
    EXPECT_EQ(result.message, "注册成功");
    EXPECT_EQ(service.lastRegisterRequest.plugin().definition().plugin_id(), "model.bellhop");
    EXPECT_EQ(service.lastRegisterRequest.plugin().definition().version(), "1.5");
    EXPECT_EQ(service.lastRegisterRequest.plugin().definition().package_digest(), std::string(64, 'a'));
    ASSERT_EQ(service.lastRegisterRequest.plugin().definition().operations_size(), 1);
    EXPECT_EQ(service.lastRegisterRequest.plugin().definition().operations(0).name(), "model.invoke");
    EXPECT_EQ(service.lastRegisterRequest.plugin().definition().limits().max_running(), 1);
    ASSERT_EQ(service.lastRegisterRequest.plugin().enabled_operations_size(), 1);
    EXPECT_EQ(service.lastRegisterRequest.instance_name(), "bellhop-1");
    EXPECT_EQ(service.registerCalls, 2);
    EXPECT_EQ(service.lastRegisterRequest.endpoint(), "127.0.0.1:9200");
    EXPECT_EQ(service.lastRegisterRequest.instance_id(), "123e4567-e89b-42d3-a456-426614174000");
}

TEST(PluginRegistrationClientTest, HeartbeatReturnsRegisteredState)
{
    RegistrationServiceFake service;
    service.heartbeatRegistered = false;
    RegistrationServer server;
    ASSERT_TRUE(server.Start(&service));
    const PluginRegistrationClientOptions client{server.Endpoint(), 1000};

    const auto result = PreparePluginRegistration(
                            client, {"123e4567-e89b-42d3-a456-426614174000",
                                     "127.0.0.1:9200",
                                     "续租测试",
                                     {MakePluginDefinition(), test::EnabledCapabilities(MakePluginDefinition())}}
    ).heartbeat();

    ASSERT_TRUE(result.transportSucceeded);
    EXPECT_FALSE(result.accepted);
    EXPECT_EQ(service.lastHeartbeatRequest.endpoint(), "127.0.0.1:9200");
    EXPECT_EQ(service.lastHeartbeatRequest.instance_id(), "123e4567-e89b-42d3-a456-426614174000");
}

TEST(PluginRegistrationClientTest, PeerRejectionKeepsTransportSuccess)
{
    RegistrationServiceFake service;
    service.registerSuccess = false;
    service.registerMessage = "相同实例的冻结声明发生变化";
    RegistrationServer server;
    ASSERT_TRUE(server.Start(&service));
    const PluginRegistrationClientOptions client{server.Endpoint(), 1000};

    const auto result = PreparePluginRegistration(
                            client, {"123e4567-e89b-42d3-a456-426614174000",
                                     "127.0.0.1:9200",
                                     "bellhop-1",
                                     {MakePluginDefinition(), dcp::test::EnabledCapabilities(MakePluginDefinition())}}
    ).registerPlugin();

    EXPECT_TRUE(result.transportSucceeded);
    EXPECT_FALSE(result.accepted);
    EXPECT_EQ(result.message, "相同实例的冻结声明发生变化");
}

TEST(PluginRegistrationClientTest, TransportFailureIsDistinctFromPeerRejection)
{
    const PluginRegistrationClientOptions client{"127.0.0.1:1", 10};

    const auto result = PreparePluginRegistration(
                            client, {"123e4567-e89b-42d3-a456-426614174000",
                                     "127.0.0.1:9200",
                                     "bellhop-1",
                                     {MakePluginDefinition(), dcp::test::EnabledCapabilities(MakePluginDefinition())}}
    ).registerPlugin();

    EXPECT_FALSE(result.transportSucceeded);
    EXPECT_FALSE(result.accepted);
    EXPECT_FALSE(result.message.empty());
}

TEST(PluginRegistrationClientTest, RegistrationMessagesDoNotCarryLegacyProtocolVersion)
{
    EXPECT_EQ(common::v11::PluginInstanceAdvertisement::descriptor()->FindFieldByName("protocol_version"), nullptr);
    EXPECT_EQ(common::v11::RegisterPluginResponse::descriptor()->FindFieldByName("protocol_version"), nullptr);
    EXPECT_EQ(common::v11::PluginHeartbeatRequest::descriptor()->FindFieldByName("protocol_version"), nullptr);
    EXPECT_EQ(common::v11::PluginHeartbeatResponse::descriptor()->FindFieldByName("protocol_version"), nullptr);
}

TEST(PluginRegistrationClientTest, InvalidInputDoesNotDispatchControlRequests)
{
    RegistrationServiceFake service;
    RegistrationServer server;
    ASSERT_TRUE(server.Start(&service));
    const PluginRegistrationClientOptions client{server.Endpoint(), 1000};
    auto invalid = PluginInstanceAdvertisement{
        "123e4567-e89b-42d3-a456-426614174000",
        "127.0.0.1:9200",
        "测试实例",
        {MakePluginDefinition(), test::EnabledCapabilities(MakePluginDefinition())}
    };
    invalid.advertisement.definition.release.packageDigest = "unbound";
    EXPECT_THROW(PreparePluginRegistration(client, invalid), std::invalid_argument);
    invalid.advertisement.definition = MakePluginDefinition();
    invalid.rpcEndpoint = "127.0.0.1:0";
    EXPECT_THROW(PreparePluginRegistration(client, invalid), std::invalid_argument);
    invalid.rpcEndpoint = "127.0.0.1:9200";
    invalid.instanceId = "wrong-instance";
    EXPECT_THROW(PreparePluginRegistration(client, invalid), std::invalid_argument);
    EXPECT_EQ(service.registerCalls, 0);
    EXPECT_THROW(PreparePluginRegistration({server.Endpoint(), 0}, invalid), std::invalid_argument);
}

}  // namespace
}  // namespace dcp
