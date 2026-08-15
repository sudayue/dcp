/**
 * @file PluginRegistrationClientV2Test.cpp
 * @brief Plugin v2 注册与 Heartbeat 客户端集成测试
 */

#include <string>

#include <brpc/closure_guard.h>
#include <brpc/server.h>
#include <gtest/gtest.h>

#include "plugin_registration_v2.pb.h"
#include "plugins/Core/PluginRegistrationClientV2.h"

namespace dcp {
namespace {

class RegistrationServiceV2Fake final : public dcp::worker::v2::PluginRegistrationService
{
public:
    void RegisterPlugin(google::protobuf::RpcController* /*controller*/,
                        const dcp::worker::v2::RegisterPluginRequest* request,
                        dcp::worker::v2::RegisterPluginResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard doneGuard(done);
        lastRegisterRequest.CopyFrom(*request);
        response->set_success(registerSuccess);
        response->set_message(registerMessage);
    }

    void PluginHeartbeat(google::protobuf::RpcController* /*controller*/,
                         const dcp::worker::v2::PluginHeartbeatRequest* request,
                         dcp::worker::v2::PluginHeartbeatResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard doneGuard(done);
        lastHeartbeatRequest.CopyFrom(*request);
        response->set_registered(heartbeatRegistered);
    }

    dcp::worker::v2::RegisterPluginRequest lastRegisterRequest;
    dcp::worker::v2::PluginHeartbeatRequest lastHeartbeatRequest;
    bool registerSuccess = true;
    std::string registerMessage = "注册成功";
    bool heartbeatRegistered = true;
};

class RegistrationServerV2 final
{
public:
    ~RegistrationServerV2() { Stop(); }

    bool Start(RegistrationServiceV2Fake* service)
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

PluginInfo MakePluginInfo()
{
    return {{PluginType::kModel, "acoustic", 12}, "Bellhop 声场模型"};
}

TEST(PluginRegistrationClientV2Test, RegisterSendsCompositeIdentityAndRuntimeToken)
{
    RegistrationServiceV2Fake service;
    RegistrationServerV2 server;
    ASSERT_TRUE(server.Start(&service));
    PluginRegistrationClientV2 client({server.Endpoint(), 1000});

    const auto result =
        client.RegisterPlugin(MakePluginInfo(), "127.0.0.1:9200", "123e4567-e89b-42d3-a456-426614174000");

    ASSERT_TRUE(result.transportSucceeded);
    EXPECT_TRUE(result.success);
    EXPECT_EQ(result.message, "注册成功");
    EXPECT_EQ(service.lastRegisterRequest.plugin().id(), 12);
    EXPECT_EQ(service.lastRegisterRequest.plugin().subtype(), "acoustic");
    EXPECT_EQ(service.lastRegisterRequest.endpoint(), "127.0.0.1:9200");
    EXPECT_EQ(service.lastRegisterRequest.instance_id(), "123e4567-e89b-42d3-a456-426614174000");
}

TEST(PluginRegistrationClientV2Test, HeartbeatReturnsRegisteredState)
{
    RegistrationServiceV2Fake service;
    service.heartbeatRegistered = false;
    RegistrationServerV2 server;
    ASSERT_TRUE(server.Start(&service));
    PluginRegistrationClientV2 client({server.Endpoint(), 1000});

    const auto result = client.PluginHeartbeat("127.0.0.1:9200", "plugin-instance");

    ASSERT_TRUE(result.transportSucceeded);
    EXPECT_FALSE(result.registered);
    EXPECT_EQ(service.lastHeartbeatRequest.endpoint(), "127.0.0.1:9200");
    EXPECT_EQ(service.lastHeartbeatRequest.instance_id(), "plugin-instance");
}

TEST(PluginRegistrationClientV2Test, PeerRejectionKeepsTransportSuccess)
{
    RegistrationServiceV2Fake service;
    service.registerSuccess = false;
    service.registerMessage = "Probe 身份不匹配";
    RegistrationServerV2 server;
    ASSERT_TRUE(server.Start(&service));
    PluginRegistrationClientV2 client({server.Endpoint(), 1000});

    const auto result = client.RegisterPlugin(MakePluginInfo(), "127.0.0.1:9200", "plugin-instance");

    EXPECT_TRUE(result.transportSucceeded);
    EXPECT_FALSE(result.success);
    EXPECT_EQ(result.message, "Probe 身份不匹配");
}

TEST(PluginRegistrationClientV2Test, TransportFailureIsDistinctFromPeerRejection)
{
    PluginRegistrationClientV2 client({"127.0.0.1:1", 10});

    const auto result = client.RegisterPlugin(MakePluginInfo(), "127.0.0.1:9200", "plugin-instance");

    EXPECT_FALSE(result.transportSucceeded);
    EXPECT_FALSE(result.success);
    EXPECT_FALSE(result.message.empty());
}

}  // namespace
}  // namespace dcp
