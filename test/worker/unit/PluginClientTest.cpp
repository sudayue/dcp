/**
 * @file PluginClientTest.cpp
 * @brief PluginClient 显式实例调用测试
 */

#include <string>
#include <thread>
#include <vector>

#include <brpc/closure_guard.h>
#include <brpc/server.h>
#include <gtest/gtest.h>

#include "Plugin/Client/PluginClient.h"

namespace dcp {
namespace {

class RecordingPluginService final : public dcp::plugin::v1::PluginRuntimeService
{
public:
    void Handshake(google::protobuf::RpcController*, const dcp::plugin::v1::PluginHandshakeRequest* request,
                   dcp::plugin::v1::PluginHandshakeResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard guard(done);
        handshakeRequest.CopyFrom(*request);
        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_OK);
        response->set_protocol_version(request->protocol_version());
        response->set_route_key(request->expected_route_key());
        response->set_instance_id(request->expected_instance_id());
        response->set_plugin_version(request->expected_plugin_version());
        response->set_metadata_digest(request->expected_metadata_digest());
    }

    void CalculateExecution(google::protobuf::RpcController*, const dcp::plugin::v1::CalculateExecutionRequest* request,
                            dcp::plugin::v1::CalculateExecutionResponse* response,
                            google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard guard(done);
        calculateRequest.CopyFrom(*request);
        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_OK);
    }

    void StartExecution(google::protobuf::RpcController*, const dcp::plugin::v1::StartExecutionRequest* request,
                        dcp::plugin::v1::StartExecutionResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard guard(done);
        startRequest.CopyFrom(*request);
        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_OK);
    }

    void GetExecution(google::protobuf::RpcController*, const dcp::plugin::v1::GetExecutionRequest* request,
                      dcp::plugin::v1::GetExecutionResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard guard(done);
        getRequest.CopyFrom(*request);
        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_OK);
    }

    void HealthCheck(google::protobuf::RpcController*, const dcp::plugin::v1::PluginHealthCheckRequest*,
                     dcp::plugin::v1::PluginHealthCheckResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard guard(done);
        ++healthCheckCount;
        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_OK);
    }

    dcp::plugin::v1::PluginHandshakeRequest handshakeRequest;
    dcp::plugin::v1::CalculateExecutionRequest calculateRequest;
    dcp::plugin::v1::StartExecutionRequest startRequest;
    dcp::plugin::v1::GetExecutionRequest getRequest;
    int healthCheckCount = 0;
};

class PluginClientTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        ASSERT_EQ(0, m_server.AddService(&m_service, brpc::SERVER_DOESNT_OWN_SERVICE));
        ASSERT_EQ(0, m_server.Start(0, nullptr));
        m_route.routeKey = "host/1001";
        m_route.instanceId = "instance-a";
        m_route.advertisedEndpoint = "127.0.0.1:" + std::to_string(m_server.listen_address().port);
        m_route.pluginVersion = "1.0.0";
        m_route.metadataDigest = "digest-a";
        m_route.protocolVersion = 3;
    }

    void TearDown() override
    {
        m_server.Stop(0);
        m_server.Join();
    }

    RecordingPluginService m_service;
    brpc::Server m_server;
    PluginRoute m_route;
};

TEST_F(PluginClientTest, CallsOnlyTheExplicitTargetAndPopulatesIdentityFields)
{
    PluginChannelPool channelPool;
    PluginClient client(channelPool);
    dcp::plugin::v1::PluginHandshakeResponse handshakeResponse;
    dcp::plugin::v1::CalculateExecutionResponse calculateResponse;
    dcp::plugin::v1::StartExecutionResponse startResponse;
    dcp::plugin::v1::GetExecutionResponse getResponse;
    dcp::plugin::v1::PluginHealthCheckResponse healthResponse;

    EXPECT_TRUE(client.Handshake(m_route, std::chrono::milliseconds(300), &handshakeResponse).succeeded);
    EXPECT_TRUE(client.CalculateExecution(m_route, R"({"input":1})", &calculateResponse).succeeded);
    EXPECT_TRUE(client.StartExecution(m_route, "job-1", R"({"input":2})", &startResponse).succeeded);
    EXPECT_TRUE(client.GetExecution(m_route, "job-1", &getResponse).succeeded);
    EXPECT_TRUE(client.HealthCheck(m_route, std::chrono::milliseconds(300), &healthResponse).succeeded);

    EXPECT_EQ("host/1001", m_service.handshakeRequest.expected_route_key());
    EXPECT_EQ("instance-a", m_service.handshakeRequest.expected_instance_id());
    EXPECT_EQ("host/1001", m_service.calculateRequest.route_key());
    EXPECT_EQ("instance-a", m_service.calculateRequest.instance_id());
    EXPECT_EQ(R"({"input":1})", m_service.calculateRequest.payload_json());
    EXPECT_EQ("job-1", m_service.startRequest.job_id());
    EXPECT_EQ("host/1001", m_service.getRequest.route_key());
    EXPECT_EQ("instance-a", m_service.getRequest.instance_id());
    EXPECT_EQ(1, m_service.healthCheckCount);
    EXPECT_EQ(1U, channelPool.Count());
}

TEST(PluginClientFailureTest, ReportsChannelCreationFailureWithoutSelectingAnotherInstance)
{
    PluginChannelPool channelPool;
    PluginClient client(channelPool);
    PluginRoute invalidRoute;
    invalidRoute.routeKey = "host/1001";
    invalidRoute.instanceId = "instance-a";
    invalidRoute.advertisedEndpoint = "invalid-endpoint";
    dcp::plugin::v1::PluginHealthCheckResponse response;

    const PluginRpcResult result = client.HealthCheck(invalidRoute, std::chrono::milliseconds(10), &response);

    EXPECT_FALSE(result.succeeded);
    EXPECT_FALSE(result.errorMessage.empty());
    EXPECT_EQ(0U, channelPool.Count());
}

TEST(PluginChannelPoolTest, ConcurrentCreationPublishesSingleEntry)
{
    constexpr int kThreadCount = 16;
    PluginChannelPool channelPool;
    PluginRoute route;
    route.instanceId = "instance-a";
    route.advertisedEndpoint = "127.0.0.1:9001";
    std::vector<std::shared_ptr<PluginChannelEntry>> channels(kThreadCount);
    std::vector<std::thread> threads;
    threads.reserve(kThreadCount);

    for (int index = 0; index < kThreadCount; ++index) {
        threads.emplace_back(
            [&channelPool, &route, &channels, index]() { channels[index] = channelPool.GetOrCreate(route); });
    }
    for (auto& thread : threads) {
        thread.join();
    }

    ASSERT_NE(nullptr, channels.front());
    for (const auto& channel : channels) {
        EXPECT_EQ(channels.front(), channel);
    }
    EXPECT_EQ(1U, channelPool.Count());
}

}  // namespace
}  // namespace dcp
