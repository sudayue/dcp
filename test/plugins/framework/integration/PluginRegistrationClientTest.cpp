#include "support/PluginCapabilitiesTestSupport.h"
/**
 * @file PluginRegistrationClientTest.cpp
 * @brief Plugin v3 注册与 Heartbeat 客户端集成测试
 */

#include <cstdint>
#include <stdexcept>
#include <string>

#include <brpc/closure_guard.h>
#include <brpc/server.h>
#include <gtest/gtest.h>

#include "plugin_registration_v6.pb.h"
#include "plugins/framework/PluginDefinition.h"
#include "plugins/framework/registration/PluginRegistrationClient.h"

namespace dcp {
namespace {

class RegistrationServiceFake final : public dcp::node::v6::PluginRegistrationService
{
public:
    void RegisterPlugin(
        google::protobuf::RpcController* /*controller*/, const dcp::node::v6::RegisterPluginRequest* request,
        dcp::node::v6::RegisterPluginResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard doneGuard(done);
        lastRegisterRequest.CopyFrom(*request);
        ++registerCalls;
        response->set_protocol_version(responseVersion);
        response->set_success(registerSuccess);
        response->set_message(registerMessage);
    }

    void PluginHeartbeat(
        google::protobuf::RpcController* /*controller*/, const dcp::node::v6::PluginHeartbeatRequest* request,
        dcp::node::v6::PluginHeartbeatResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard doneGuard(done);
        lastHeartbeatRequest.CopyFrom(*request);
        response->set_protocol_version(responseVersion);
        response->set_registered(heartbeatRegistered);
    }

    dcp::node::v6::RegisterPluginRequest lastRegisterRequest;
    dcp::node::v6::PluginHeartbeatRequest lastHeartbeatRequest;
    int registerCalls = 0;
    std::uint32_t responseVersion = 6;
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

plugin::PluginDefinition MakePluginDefinition()
{
    plugin::PluginDefinition descriptor;
    descriptor.release.pluginId = "model.bellhop";
    descriptor.metadata.displayName = "Bellhop 声场模型";
    descriptor.metadata.source = PluginSource::kExternal;
    descriptor.metadata.adapter = "model";
    descriptor.release.version = "1.5";
    descriptor.release.packageDigest.assign(64, 'a');
    descriptor.operations = {{"model.invoke", {"model.json", 1}, {"model.json", 1}}};
    return descriptor;
}

TEST(PluginRegistrationClientTest, RegisterSendsExactReleaseOperationCapacityAndProcessIdentity)
{
    RegistrationServiceFake service;
    RegistrationServer server;
    ASSERT_TRUE(server.Start(&service));
    PluginRegistrationClient client({server.Endpoint(), 1000});

    const auto result = client.RegisterPlugin(
        MakePluginDefinition(), "127.0.0.1:9200", "123e4567-e89b-42d3-a456-426614174000", "bellhop-1",
        dcp::test::EnabledCapabilities(MakePluginDefinition())
    );

    ASSERT_TRUE(result.transportSucceeded);
    EXPECT_TRUE(result.accepted);
    EXPECT_EQ(result.message, "注册成功");
    EXPECT_EQ(service.lastRegisterRequest.protocol_version(), 6);
    EXPECT_EQ(service.lastRegisterRequest.plugin().definition().plugin_id(), "model.bellhop");
    EXPECT_EQ(service.lastRegisterRequest.plugin().definition().version(), "1.5");
    EXPECT_EQ(service.lastRegisterRequest.plugin().definition().package_digest(), std::string(64, 'a'));
    ASSERT_EQ(service.lastRegisterRequest.plugin().definition().operations_size(), 1);
    EXPECT_EQ(service.lastRegisterRequest.plugin().definition().operations(0).name(), "model.invoke");
    EXPECT_EQ(service.lastRegisterRequest.plugin().definition().limits().max_running(), 1);
    ASSERT_EQ(service.lastRegisterRequest.plugin().enabled_operations_size(), 1);
    EXPECT_EQ(service.lastRegisterRequest.instance_name(), "bellhop-1");
    EXPECT_EQ(service.registerCalls, 1);
    EXPECT_EQ(service.lastRegisterRequest.endpoint(), "127.0.0.1:9200");
    EXPECT_EQ(service.lastRegisterRequest.instance_id(), "123e4567-e89b-42d3-a456-426614174000");
}

TEST(PluginRegistrationClientTest, HeartbeatReturnsRegisteredState)
{
    RegistrationServiceFake service;
    service.heartbeatRegistered = false;
    RegistrationServer server;
    ASSERT_TRUE(server.Start(&service));
    PluginRegistrationClient client({server.Endpoint(), 1000});

    const auto result = client.PluginHeartbeat("127.0.0.1:9200", "123e4567-e89b-42d3-a456-426614174000");

    ASSERT_TRUE(result.transportSucceeded);
    EXPECT_FALSE(result.accepted);
    EXPECT_EQ(service.lastHeartbeatRequest.protocol_version(), 6);
    EXPECT_EQ(service.lastHeartbeatRequest.endpoint(), "127.0.0.1:9200");
    EXPECT_EQ(service.lastHeartbeatRequest.instance_id(), "123e4567-e89b-42d3-a456-426614174000");
}

TEST(PluginRegistrationClientTest, PeerRejectionKeepsTransportSuccess)
{
    RegistrationServiceFake service;
    service.registerSuccess = false;
    service.registerMessage = "Probe 身份不匹配";
    RegistrationServer server;
    ASSERT_TRUE(server.Start(&service));
    PluginRegistrationClient client({server.Endpoint(), 1000});

    const auto result = client.RegisterPlugin(
        MakePluginDefinition(), "127.0.0.1:9200", "123e4567-e89b-42d3-a456-426614174000", "bellhop-1",
        dcp::test::EnabledCapabilities(MakePluginDefinition())
    );

    EXPECT_TRUE(result.transportSucceeded);
    EXPECT_FALSE(result.accepted);
    EXPECT_EQ(result.message, "Probe 身份不匹配");
}

TEST(PluginRegistrationClientTest, TransportFailureIsDistinctFromPeerRejection)
{
    PluginRegistrationClient client({"127.0.0.1:1", 10});

    const auto result = client.RegisterPlugin(
        MakePluginDefinition(), "127.0.0.1:9200", "123e4567-e89b-42d3-a456-426614174000", "bellhop-1",
        dcp::test::EnabledCapabilities(MakePluginDefinition())
    );

    EXPECT_FALSE(result.transportSucceeded);
    EXPECT_FALSE(result.accepted);
    EXPECT_FALSE(result.message.empty());
}

TEST(PluginRegistrationClientTest, VersionMismatchCannotEstablishRegistration)
{
    RegistrationServiceFake service;
    service.responseVersion = 2;
    RegistrationServer server;
    ASSERT_TRUE(server.Start(&service));
    PluginRegistrationClient client({server.Endpoint(), 1000});
    const auto registration = client.RegisterPlugin(
        MakePluginDefinition(), "127.0.0.1:9200", "123e4567-e89b-42d3-a456-426614174000", "bellhop-1",
        dcp::test::EnabledCapabilities(MakePluginDefinition())
    );
    EXPECT_TRUE(registration.transportSucceeded);
    EXPECT_FALSE(registration.accepted);
    const auto heartbeat = client.PluginHeartbeat("127.0.0.1:9200", "123e4567-e89b-42d3-a456-426614174000");
    EXPECT_TRUE(heartbeat.transportSucceeded);
    EXPECT_FALSE(heartbeat.accepted);
    EXPECT_EQ(service.registerCalls, 1);
}

TEST(PluginRegistrationClientTest, InvalidInputDoesNotDispatchControlRequests)
{
    RegistrationServiceFake service;
    RegistrationServer server;
    ASSERT_TRUE(server.Start(&service));
    PluginRegistrationClient client({server.Endpoint(), 1000});
    auto descriptor = MakePluginDefinition();
    descriptor.release.packageDigest = "unbound";
    EXPECT_FALSE(client
                     .RegisterPlugin(
                         descriptor, "127.0.0.1:9200", "123e4567-e89b-42d3-a456-426614174000", "bellhop-1",
                         dcp::test::EnabledCapabilities(descriptor)
                     )
                     .transportSucceeded);
    EXPECT_FALSE(client
                     .RegisterPlugin(
                         MakePluginDefinition(), "127.0.0.1:0", "123e4567-e89b-42d3-a456-426614174000", "bellhop-1",
                         dcp::test::EnabledCapabilities(MakePluginDefinition())
                     )
                     .transportSucceeded);
    EXPECT_FALSE(client.PluginHeartbeat("127.0.0.1:9200", "wrong-instance").transportSucceeded);
    EXPECT_EQ(service.registerCalls, 0);
    EXPECT_THROW(
        PluginRegistrationClient((PluginRegistrationClientOptions{server.Endpoint(), 0})), std::invalid_argument
    );
}

}  // namespace
}  // namespace dcp
