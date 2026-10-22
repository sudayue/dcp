#include "support/PluginRegistrationTestSupport.h"
/**
 * @file PluginRegistrationClientTest.cpp
 * @brief Plugin v13 注册与 Heartbeat 客户端集成测试
 */

#include <chrono>
#include <stdexcept>
#include <string>
#include <thread>

#include <brpc/closure_guard.h>
#include <brpc/server.h>
#include <gtest/gtest.h>

#include "contracts/PluginContract.h"
#include "plugin_registration_service.pb.h"
#include "plugins/framework/registration/PluginRegistrationClient.h"

namespace dcp {
namespace {

class RegistrationServiceFake final : public dcp::node::v13::PluginRegistrationService
{
public:
    void RegisterPlugin(
        google::protobuf::RpcController* /*controller*/, const dcp::common::v13::PluginInstanceAdvertisement* request,
        dcp::common::v13::RegisterPluginResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard doneGuard(done);
        lastRegisterRequest.CopyFrom(*request);
        ++registerCalls;
        std::this_thread::sleep_for(responseDelay);

        response->set_success(registerSuccess);
        response->set_message(registerMessage);
    }

    void PluginHeartbeat(
        google::protobuf::RpcController* /*controller*/, const dcp::common::v13::PluginHeartbeatRequest* request,
        dcp::common::v13::PluginHeartbeatResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard doneGuard(done);
        lastHeartbeatRequest.CopyFrom(*request);
        ++heartbeatCalls;
        std::this_thread::sleep_for(responseDelay);

        response->set_registered(heartbeatRegistered);
    }

    dcp::common::v13::PluginInstanceAdvertisement lastRegisterRequest;
    dcp::common::v13::PluginHeartbeatRequest lastHeartbeatRequest;
    int registerCalls = 0;
    int heartbeatCalls = 0;
    std::chrono::milliseconds responseDelay{0};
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

PluginAdvertisement MakePluginAdvertisement()
{
    PluginAdvertisement descriptor;
    descriptor.publishedLimits = {1, 64, 64 * 1024 * 1024, 16 * 1024 * 1024, 64 * 1024 * 1024};
    descriptor.contract.release.pluginId = "model.bellhop";
    descriptor.displayName = "Bellhop 声场模型";
    descriptor.contract.release.version = "1.5";
    descriptor.contract.operations = {{"model.invoke", PayloadEncoding::kJson, PayloadEncoding::kJson}};
    return descriptor;
}

TEST(PluginRegistrationClientTest, RegisterSendsExactReleaseOperationCapacityAndProcessIdentity)
{
    RegistrationServiceFake service;
    RegistrationServer server;
    ASSERT_TRUE(server.Start(&service));
    const PluginRegistrationClientOptions client{server.Endpoint(), 1000};

    auto instance = PluginInstanceAdvertisement{
        "123e4567-e89b-42d3-a456-426614174000", "127.0.0.1:9200", "bellhop-1",
        test::EnableAllOperations(MakePluginAdvertisement())
    };
    const auto transport = PreparePluginRegistration(client, instance);
    instance.instanceName = "原值已改变";
    instance.advertisement.contract.release.version += "+other";
    const auto result = transport.registerPlugin();
    ASSERT_TRUE(transport.registerPlugin().accepted);

    ASSERT_TRUE(result.transportSucceeded);
    EXPECT_TRUE(result.accepted);
    EXPECT_EQ(result.message, "注册成功");
    EXPECT_EQ(service.lastRegisterRequest.plugin().definition().plugin_id(), "model.bellhop");
    EXPECT_EQ(service.lastRegisterRequest.plugin().definition().version(), "1.5");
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
                            client, {"123e4567-e89b-42d3-a456-426614174000", "127.0.0.1:9200", "续租测试",
                                     test::EnableAllOperations(MakePluginAdvertisement())}
    )
                            .heartbeat();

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
                            client, {"123e4567-e89b-42d3-a456-426614174000", "127.0.0.1:9200", "bellhop-1",
                                     test::EnableAllOperations(MakePluginAdvertisement())}
    )
                            .registerPlugin();

    EXPECT_TRUE(result.transportSucceeded);
    EXPECT_FALSE(result.accepted);
    EXPECT_EQ(result.message, "相同实例的冻结声明发生变化");
}

TEST(PluginRegistrationClientTest, TransportFailureIsDistinctFromPeerRejection)
{
    const PluginRegistrationClientOptions client{"127.0.0.1:1", 10};

    const auto result = PreparePluginRegistration(
                            client, {"123e4567-e89b-42d3-a456-426614174000", "127.0.0.1:9200", "bellhop-1",
                                     test::EnableAllOperations(MakePluginAdvertisement())}
    )
                            .registerPlugin();

    EXPECT_FALSE(result.transportSucceeded);
    EXPECT_FALSE(result.accepted);
    EXPECT_FALSE(result.message.empty());
}

TEST(PluginRegistrationClientTest, RegistrationAndHeartbeatInheritChannelTimeoutWithoutRetry)
{
    RegistrationServiceFake service;
    service.responseDelay = std::chrono::milliseconds(150);
    RegistrationServer server;
    ASSERT_TRUE(server.Start(&service));
    const PluginRegistrationClientOptions client{server.Endpoint(), 50};
    const auto transport = PreparePluginRegistration(
        client, {"123e4567-e89b-42d3-a456-426614174000", "127.0.0.1:9200", "超时测试",
                 test::EnableAllOperations(MakePluginAdvertisement())}
    );

    const auto registration = transport.registerPlugin();
    const auto heartbeat = transport.heartbeat();
    server.Stop();

    EXPECT_FALSE(registration.transportSucceeded);
    EXPECT_FALSE(registration.accepted);
    EXPECT_FALSE(registration.message.empty());
    EXPECT_FALSE(heartbeat.transportSucceeded);
    EXPECT_FALSE(heartbeat.accepted);
    EXPECT_FALSE(heartbeat.message.empty());
    EXPECT_EQ(service.registerCalls, 1);
    EXPECT_EQ(service.heartbeatCalls, 1);
}

TEST(PluginRegistrationClientTest, RegistrationMessagesDoNotCarryLegacyProtocolVersion)
{
    EXPECT_EQ(common::v13::PluginInstanceAdvertisement::descriptor()->FindFieldByName("protocol_version"), nullptr);
    EXPECT_EQ(common::v13::RegisterPluginResponse::descriptor()->FindFieldByName("protocol_version"), nullptr);
    EXPECT_EQ(common::v13::PluginHeartbeatRequest::descriptor()->FindFieldByName("protocol_version"), nullptr);
    EXPECT_EQ(common::v13::PluginHeartbeatResponse::descriptor()->FindFieldByName("protocol_version"), nullptr);
}

}  // namespace
}  // namespace dcp
