/**
 * @file PluginRegServiceTest.cpp
 * @brief Plugin 单次注册握手合同测试
 */

#include <atomic>
#include <chrono>
#include <string>
#include <thread>

#include <brpc/closure_guard.h>
#include <brpc/server.h>
#include <gtest/gtest.h>

#include "Plugin/PluginRegService.h"
#include "plugin_runtime.pb.h"

namespace dcp {
namespace {

class RecordingRegistrationPort final : public PluginRegistrationPort
{
public:
    PluginRegistrationResult Register(const PluginRegistrationClaim& /*claim*/) override
    {
        ++registerCount;
        return {PluginRegistrationStatus::kRegistered, {}, "注册成功", {}};
    }

    bool Renew(const std::string& /*routeKey*/, const std::string& /*instanceId*/,
               std::chrono::milliseconds /*leaseTtl*/) override
    {
        return false;
    }

    bool Unregister(const std::string& /*routeKey*/, const std::string& /*instanceId*/) override { return false; }

    int registerCount = 0;
};

class RejectingPluginRuntimeService final : public dcp::plugin::v1::PluginRuntimeService
{
public:
    void Handshake(google::protobuf::RpcController* /*controller*/,
                   const dcp::plugin::v1::PluginHandshakeRequest* /*request*/,
                   dcp::plugin::v1::PluginHandshakeResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard doneGuard(done);
        handshakeCount.fetch_add(1, std::memory_order_relaxed);
        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_UNAVAILABLE);
    }

    std::atomic<int> handshakeCount{0};
};

class SlowPluginRuntimeService final : public dcp::plugin::v1::PluginRuntimeService
{
public:
    void Handshake(google::protobuf::RpcController* /*controller*/,
                   const dcp::plugin::v1::PluginHandshakeRequest* /*request*/,
                   dcp::plugin::v1::PluginHandshakeResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard doneGuard(done);
        handshakeCount.fetch_add(1, std::memory_order_relaxed);
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_OK);
    }

    std::atomic<int> handshakeCount{0};
};

dcp::worker::v1::RegisterPluginRequest MakeRequest()
{
    dcp::worker::v1::RegisterPluginRequest request;
    request.set_route_key("host/20");
    request.set_instance_id("11111111-1111-4111-8111-111111111111");
    request.set_rpc_endpoint("127.0.0.1:1");
    request.set_protocol_version(kPluginProtocolVersion);
    request.set_plugin_version("1.0.0");
    request.set_metadata_digest("digest-unavailable-plugin");
    auto* descriptor = request.mutable_plugin_descriptor();
    descriptor->set_plugin_id(20);
    descriptor->set_type(dcp::v1::PLUGIN_TYPE_HOST);
    descriptor->mutable_host()->add_capabilities("calculate");
    return request;
}

TEST(PluginRegServiceTest, DefaultHandshakeTimeoutIsThreeSeconds)
{
    const PluginHandshakeOptions options;

    EXPECT_EQ(std::chrono::seconds(3), options.timeout);
}

TEST(PluginRegServiceTest, RegisterPluginAttemptsHandshakeOnlyOnce)
{
    RejectingPluginRuntimeService runtimeService;
    brpc::Server server;
    ASSERT_EQ(0, server.AddService(&runtimeService, brpc::SERVER_DOESNT_OWN_SERVICE));
    brpc::ServerOptions serverOptions;
    serverOptions.idle_timeout_sec = -1;
    ASSERT_EQ(0, server.Start("127.0.0.1:0", &serverOptions));

    RecordingRegistrationPort registrationPort;
    PluginHandshakeOptions options;
    options.timeout = std::chrono::milliseconds(100);
    PluginRegService service(&registrationPort, kDefaultPluginLeaseTtlMs, options);
    auto request = MakeRequest();
    request.set_rpc_endpoint("127.0.0.1:" + std::to_string(server.listen_address().port));
    dcp::worker::v1::RegisterPluginResponse response;

    service.RegisterPlugin(nullptr, &request, &response, nullptr);

    EXPECT_EQ(dcp::v1::OPERATION_CODE_UNAVAILABLE, response.status().code());
    EXPECT_EQ(1, runtimeService.handshakeCount.load(std::memory_order_relaxed));
    EXPECT_EQ(0, registrationPort.registerCount);
    server.Stop(0);
    server.Join();
}

TEST(PluginRegServiceTest, HandshakeReturnsUnavailableAtConfiguredDeadline)
{
    SlowPluginRuntimeService runtimeService;
    brpc::Server server;
    ASSERT_EQ(0, server.AddService(&runtimeService, brpc::SERVER_DOESNT_OWN_SERVICE));
    brpc::ServerOptions serverOptions;
    serverOptions.idle_timeout_sec = -1;
    ASSERT_EQ(0, server.Start("127.0.0.1:0", &serverOptions));

    RecordingRegistrationPort registrationPort;
    PluginHandshakeOptions options;
    options.timeout = std::chrono::milliseconds(50);
    PluginRegService service(&registrationPort, kDefaultPluginLeaseTtlMs, options);
    auto request = MakeRequest();
    request.set_rpc_endpoint("127.0.0.1:" + std::to_string(server.listen_address().port));
    dcp::worker::v1::RegisterPluginResponse response;

    const auto startedAt = std::chrono::steady_clock::now();
    service.RegisterPlugin(nullptr, &request, &response, nullptr);
    const auto elapsed = std::chrono::steady_clock::now() - startedAt;

    EXPECT_EQ(dcp::v1::OPERATION_CODE_UNAVAILABLE, response.status().code());
    EXPECT_EQ(1, runtimeService.handshakeCount.load(std::memory_order_relaxed));
    EXPECT_EQ(0, registrationPort.registerCount);
    EXPECT_LT(elapsed, std::chrono::milliseconds(250));
    server.Stop(0);
    server.Join();
}

TEST(PluginRegServiceTest, HostNegativeOnePluginIdIsRejectedByValidation)
{
    RecordingRegistrationPort registrationPort;
    PluginHandshakeOptions options;
    options.timeout = std::chrono::milliseconds(10);
    PluginRegService service(&registrationPort, kDefaultPluginLeaseTtlMs, options);

    auto request = MakeRequest();
    request.mutable_plugin_descriptor()->set_plugin_id(-1);

    dcp::worker::v1::RegisterPluginResponse response;
    service.RegisterPlugin(nullptr, &request, &response, nullptr);

    EXPECT_EQ(dcp::v1::OPERATION_CODE_INVALID_ARGUMENT, response.status().code());
    EXPECT_EQ(0, registrationPort.registerCount);
}

TEST(PluginRegServiceTest, HostPositivePluginIdAndCanonicalRoutePassValidation)
{
    RecordingRegistrationPort registrationPort;
    PluginHandshakeOptions options;
    options.timeout = std::chrono::milliseconds(10);
    PluginRegService service(&registrationPort, kDefaultPluginLeaseTtlMs, options);

    auto request = MakeRequest();
    request.set_route_key("host/20");
    request.mutable_plugin_descriptor()->set_plugin_id(20);

    dcp::worker::v1::RegisterPluginResponse response;
    service.RegisterPlugin(nullptr, &request, &response, nullptr);

    EXPECT_NE(dcp::v1::OPERATION_CODE_INVALID_ARGUMENT, response.status().code());
    EXPECT_EQ(0, registrationPort.registerCount);
}

}  // namespace
}  // namespace dcp
