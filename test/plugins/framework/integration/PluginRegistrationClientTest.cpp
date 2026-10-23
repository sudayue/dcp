#include "support/PluginRegistrationTestSupport.h"
/**
 * @file PluginRegistrationClientTest.cpp
 * @brief Plugin v13 注册与 Heartbeat 客户端集成测试
 */

#include <chrono>
#include <stdexcept>
#include <string>
#include <thread>

#include <brpc/channel.h>
#include <brpc/closure_guard.h>
#include <brpc/controller.h>
#include <brpc/server.h>
#include <google/protobuf/descriptor.pb.h>
#include <gtest/gtest.h>

#include "contracts/PluginContract.h"
#include "dcp/ProtocolVersion.h"
#include "plugin_registration_service.pb.h"
#include "plugins/framework/registration/PluginRegistrationClient.h"

namespace dcp {
namespace {

class RegistrationServiceFake final : public dcp::node::PluginRegistrationService
{
public:
    void RegisterPlugin(
        google::protobuf::RpcController* /*controller*/, const dcp::common::RegisterPluginRequest* request,
        dcp::common::RegisterPluginResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard doneGuard(done);
        EXPECT_EQ(request->protocol_version(), protocol::kRpcVersion);
        lastRegisterRequest.CopyFrom(*request);
        ++registerCalls;
        std::this_thread::sleep_for(responseDelay);

        response->set_protocol_version(responseVersion);
        response->set_success(registerSuccess);
        response->set_message(registerMessage);
    }

    void PluginHeartbeat(
        google::protobuf::RpcController* /*controller*/, const dcp::common::PluginHeartbeatRequest* request,
        dcp::common::PluginHeartbeatResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard doneGuard(done);
        lastHeartbeatRequest.CopyFrom(*request);
        ++heartbeatCalls;
        std::this_thread::sleep_for(responseDelay);

        response->set_registered(heartbeatRegistered);
    }

    dcp::common::RegisterPluginRequest lastRegisterRequest;
    dcp::common::PluginHeartbeatRequest lastHeartbeatRequest;
    int registerCalls = 0;
    int heartbeatCalls = 0;
    std::chrono::milliseconds responseDelay{0};
    bool registerSuccess = true;
    std::uint32_t responseVersion = protocol::kRpcVersion;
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
    const auto& sent = service.lastRegisterRequest.instance();
    EXPECT_EQ(sent.plugin().definition().plugin_id(), "model.bellhop");
    EXPECT_EQ(sent.plugin().definition().version(), "1.5");
    ASSERT_EQ(sent.plugin().definition().operations_size(), 1);
    EXPECT_EQ(sent.plugin().definition().operations(0).name(), "model.invoke");
    EXPECT_EQ(sent.plugin().definition().limits().max_running(), 1);
    ASSERT_EQ(sent.plugin().enabled_operations_size(), 1);
    EXPECT_EQ(sent.instance_name(), "bellhop-1");
    EXPECT_EQ(service.registerCalls, 2);
    EXPECT_EQ(sent.endpoint(), "127.0.0.1:9200");
    EXPECT_EQ(sent.instance_id(), "123e4567-e89b-42d3-a456-426614174000");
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

TEST(PluginRegistrationClientTest, VersionedServiceNameIsRejectedBeforeEnteringCurrentService)
{
    RegistrationServiceFake service;
    RegistrationServer server;
    ASSERT_TRUE(server.Start(&service));
    // 注入旧进程调用的完整服务名；正文采用线兼容类型，使失败只能来自服务版本边界。
    google::protobuf::FileDescriptorProto legacy;
    legacy.set_name("legacy_plugin_registration_test.proto");
    legacy.set_package("dcp.node.v14");
    legacy.add_dependency(dcp::common::RegisterPluginRequest::descriptor()->file()->name());
    auto* legacyService = legacy.add_service();
    legacyService->set_name("PluginRegistrationService");
    auto* method = legacyService->add_method();
    method->set_name("RegisterPlugin");
    method->set_input_type("." + std::string(dcp::common::RegisterPluginRequest::descriptor()->full_name()));
    method->set_output_type("." + std::string(dcp::common::RegisterPluginResponse::descriptor()->full_name()));
    google::protobuf::DescriptorPool pool(google::protobuf::DescriptorPool::generated_pool());
    const auto* file = pool.BuildFile(legacy);
    ASSERT_NE(file, nullptr);
    brpc::Channel channel;
    brpc::ChannelOptions options;
    options.max_retry = 0;
    options.timeout_ms = 1000;
    ASSERT_EQ(channel.Init(server.Endpoint().c_str(), &options), 0);
    dcp::common::RegisterPluginRequest request;
    request.set_protocol_version(protocol::kRpcVersion);
    dcp::common::RegisterPluginResponse response;
    brpc::Controller controller;
    channel.CallMethod(file->service(0)->method(0), &controller, &request, &response, nullptr);
    EXPECT_TRUE(controller.Failed()) << "旧版本不得进入登记处理";
    EXPECT_FALSE(response.success());
    server.Stop();
    EXPECT_EQ(service.registerCalls, 0);
    EXPECT_EQ(service.heartbeatCalls, 0);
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

TEST(PluginRegistrationClientTest, WrongOrMissingResponseVersionNeverAcceptsRegistration)
{
    RegistrationServiceFake service;
    RegistrationServer server;
    ASSERT_TRUE(server.Start(&service));
    const auto transport = PreparePluginRegistration(
        {server.Endpoint(), 1000}, {"123e4567-e89b-42d3-a456-426614174000", "127.0.0.1:9200", "版本测试",
                                    test::EnableAllOperations(MakePluginAdvertisement())}
    );
    for (const auto version : {0U, protocol::kRpcVersion - 1, protocol::kRpcVersion + 1}) {
        service.responseVersion = version;
        const auto result = transport.registerPlugin();
        EXPECT_TRUE(result.transportSucceeded);
        EXPECT_FALSE(result.accepted);
        EXPECT_NE(result.message.find("版本不匹配"), std::string::npos);
    }
    service.responseVersion = protocol::kRpcVersion;
    EXPECT_TRUE(transport.registerPlugin().accepted);
}

TEST(PluginRegistrationClientTest, OnlyRegistrationHandshakeCarriesVersion)
{
    EXPECT_EQ(dcp::common::PluginInstanceAdvertisement::descriptor()->FindFieldByName("protocol_version"), nullptr);
    EXPECT_NE(dcp::common::RegisterPluginRequest::descriptor()->FindFieldByName("protocol_version"), nullptr);
    EXPECT_NE(dcp::common::RegisterPluginResponse::descriptor()->FindFieldByName("protocol_version"), nullptr);
    EXPECT_EQ(dcp::common::PluginHeartbeatRequest::descriptor()->FindFieldByName("protocol_version"), nullptr);
    EXPECT_EQ(dcp::common::PluginHeartbeatResponse::descriptor()->FindFieldByName("protocol_version"), nullptr);
}

}  // namespace
}  // namespace dcp
