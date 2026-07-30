/**
 * @file PluginHealthMonitorTest.cpp
 * @brief PluginHealthMonitor 生命周期与状态反馈测试
 */

#include <atomic>
#include <chrono>
#include <thread>

#include <brpc/closure_guard.h>
#include <brpc/server.h>
#include <gtest/gtest.h>

#include "Plugin/Client/PluginChannelPool.h"
#include "Plugin/Client/PluginClient.h"
#include "Plugin/Health/PluginHealthMonitor.h"
#include "Plugin/Directory/PluginDirectory.h"

namespace dcp {
namespace {

PluginRegistrationClaim MakeClaim()
{
    PluginRegistrationClaim claim;
    claim.routeKey = "host/1001";
    claim.instanceId = "instance-a";
    claim.advertisedEndpoint = "127.0.0.1:1";
    claim.pluginVersion = "1.0.0";
    claim.pluginType = "host";
    claim.metadataDigest = "digest-a";
    claim.protocolVersion = 3;
    claim.port = 1;
    claim.pluginId = 1001;
    claim.functions = {"calculate"};
    claim.leaseTtl = std::chrono::seconds(30);
    return claim;
}

class CountingHealthService final : public dcp::plugin::v1::PluginRuntimeService
{
public:
    void HealthCheck(google::protobuf::RpcController*, const dcp::plugin::v1::PluginHealthCheckRequest*,
                     dcp::plugin::v1::PluginHealthCheckResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard doneGuard(done);
        count.fetch_add(1, std::memory_order_relaxed);
        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_OK);
    }

    std::atomic<int> count{0};
};

TEST(PluginHealthMonitorTest, FailedProbesFeedBackAndEvictAtConfiguredThreshold)
{
    PluginDirectory directory;
    ASSERT_TRUE(directory.Register(MakeClaim()).IsSuccess());
    PluginChannelPool channelPool;
    PluginClient client(channelPool);
    PluginHealthMonitorOptions options;
    options.failureThreshold = 2;
    PluginHealthMonitor monitor(directory, client, options);

    monitor.ProbeOnce();
    EXPECT_TRUE(directory.FindRoute("host/1001").has_value());

    monitor.ProbeOnce();
    EXPECT_FALSE(directory.FindRoute("host/1001").has_value());
}

TEST(PluginHealthMonitorTest, StopWakesLongPeriodicWaitPromptly)
{
    PluginDirectory directory;
    PluginChannelPool channelPool;
    PluginClient client(channelPool);
    PluginHealthMonitorOptions options;
    options.probeInterval = std::chrono::seconds(60);
    PluginHealthMonitor monitor(directory, client, options);
    ASSERT_TRUE(monitor.Start());

    const auto startedAt = std::chrono::steady_clock::now();
    monitor.Stop();

    EXPECT_LT(std::chrono::steady_clock::now() - startedAt, std::chrono::seconds(1));
}

TEST(PluginHealthMonitorTest, HonorsSubSecondProbeInterval)
{
    CountingHealthService service;
    brpc::Server server;
    ASSERT_EQ(0, server.AddService(&service, brpc::SERVER_DOESNT_OWN_SERVICE));
    ASSERT_EQ(0, server.Start("127.0.0.1:0", nullptr));
    PluginDirectory directory;
    PluginRegistrationClaim claim = MakeClaim();
    claim.advertisedEndpoint = "127.0.0.1:" + std::to_string(server.listen_address().port);
    claim.port = server.listen_address().port;
    ASSERT_TRUE(directory.Register(claim).IsSuccess());
    PluginChannelPool channelPool;
    PluginClient client(channelPool);
    PluginHealthMonitorOptions options;
    options.probeInterval = std::chrono::milliseconds(50);
    PluginHealthMonitor monitor(directory, client, options);
    ASSERT_TRUE(monitor.Start());

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    while (service.count.load(std::memory_order_relaxed) < 2 && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    monitor.Stop();
    EXPECT_GE(service.count.load(std::memory_order_relaxed), 2);
    server.Stop(0);
    server.Join();
}

}  // namespace
}  // namespace dcp
