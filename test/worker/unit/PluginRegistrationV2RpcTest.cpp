/**
 * @file PluginRegistrationV2RpcTest.cpp
 * @brief Worker Plugin v2 注册 ticket、实例 fencing 与身份校验测试
 */

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>

#include <gtest/gtest.h>

#include "Plugin/PluginRegistrationV2Rpc.h"

#include "Plugin/PluginClient.h"

namespace dcp {
namespace {

constexpr char kOldInstanceId[] = "11111111-1111-4111-8111-111111111111";
constexpr char kNewInstanceId[] = "22222222-2222-4222-8222-222222222222";
constexpr char kEndpoint[] = "127.0.0.1:9200";

PluginInfo TestPlugin()
{
    return {{PluginType::kModel, "acoustic", 12}, "Bellhop 声场模型"};
}

PluginProbeResult SuccessfulProbe(const std::string& instanceId)
{
    return {true, TestPlugin(), instanceId, {}};
}

dcp::worker::v2::RegisterPluginRequest MakeRequest(const std::string& instanceId)
{
    dcp::worker::v2::RegisterPluginRequest request;
    request.mutable_plugin()->set_type(dcp::common::v2::Plugin::MODEL);
    request.mutable_plugin()->set_subtype("acoustic");
    request.mutable_plugin()->set_id(12);
    request.mutable_plugin()->set_name("Bellhop 声场模型");
    request.set_endpoint(kEndpoint);
    request.set_instance_id(instanceId);
    return request;
}

class PluginRegistrationV2RpcTest : public ::testing::Test
{
protected:
    PluginRegistrationV2RpcTest()
        : m_service({}, m_directory, [&](const worker::PluginTarget& target, std::string_view payload) {
              return m_client.Calculate(target, payload);
          })
    {
    }

    PluginDirectory m_directory;
    PluginClient m_client;
    PluginService m_service;
};

TEST_F(PluginRegistrationV2RpcTest, ProbeMismatchLeavesDirectoryUnchanged)
{
    PluginRegistrationV2Rpc rpc(m_service, [](const std::string&) { return SuccessfulProbe(kNewInstanceId); });
    const auto request = MakeRequest(kOldInstanceId);
    dcp::worker::v2::RegisterPluginResponse response;

    rpc.RegisterPlugin(nullptr, &request, &response, nullptr);

    EXPECT_FALSE(response.success());
    EXPECT_EQ(m_directory.Count(), 0U);
}

TEST_F(PluginRegistrationV2RpcTest, StaleHeartbeatCannotTouchReplacement)
{
    std::string probedInstance = kOldInstanceId;
    PluginRegistrationV2Rpc rpc(m_service,
                                [&probedInstance](const std::string&) { return SuccessfulProbe(probedInstance); });
    auto oldRequest = MakeRequest(kOldInstanceId);
    dcp::worker::v2::RegisterPluginResponse oldResponse;
    rpc.RegisterPlugin(nullptr, &oldRequest, &oldResponse, nullptr);
    ASSERT_TRUE(oldResponse.success());

    probedInstance = kNewInstanceId;
    auto newRequest = MakeRequest(kNewInstanceId);
    dcp::worker::v2::RegisterPluginResponse newResponse;
    rpc.RegisterPlugin(nullptr, &newRequest, &newResponse, nullptr);
    ASSERT_TRUE(newResponse.success());

    dcp::worker::v2::PluginHeartbeatRequest staleHeartbeat;
    staleHeartbeat.set_endpoint(kEndpoint);
    staleHeartbeat.set_instance_id(kOldInstanceId);
    dcp::worker::v2::PluginHeartbeatResponse heartbeatResponse;
    rpc.PluginHeartbeat(nullptr, &staleHeartbeat, &heartbeatResponse, nullptr);

    EXPECT_FALSE(heartbeatResponse.registered());
    ASSERT_TRUE(m_directory.Find(kNewInstanceId).has_value());
}

TEST_F(PluginRegistrationV2RpcTest, DelayedOldRequestIsRejectedAfterNewRuntimeIsVisible)
{
    PluginRegistrationV2Rpc rpc(m_service, [](const std::string&) { return SuccessfulProbe(kNewInstanceId); });
    auto newRequest = MakeRequest(kNewInstanceId);
    dcp::worker::v2::RegisterPluginResponse newResponse;
    rpc.RegisterPlugin(nullptr, &newRequest, &newResponse, nullptr);
    ASSERT_TRUE(newResponse.success());

    auto delayedOldRequest = MakeRequest(kOldInstanceId);
    dcp::worker::v2::RegisterPluginResponse oldResponse;
    rpc.RegisterPlugin(nullptr, &delayedOldRequest, &oldResponse, nullptr);

    EXPECT_FALSE(oldResponse.success());
    EXPECT_FALSE(m_directory.Find(kOldInstanceId).has_value());
    EXPECT_TRUE(m_directory.Find(kNewInstanceId).has_value());
}

TEST_F(PluginRegistrationV2RpcTest, TicketContractOlderProbeCompletingAfterNewerCommitIsStaleNoOp)
{
    std::mutex probeMutex;
    std::condition_variable probeCondition;
    bool oldProbeEntered = false;
    bool releaseOldProbe = false;
    std::atomic<int> probeCount{0};
    PluginRegistrationV2Rpc rpc(m_service, [&](const std::string&) {
        const int invocation = probeCount.fetch_add(1);
        if (invocation == 0) {
            std::unique_lock<std::mutex> lock(probeMutex);
            oldProbeEntered = true;
            probeCondition.notify_all();
            probeCondition.wait(lock, [&releaseOldProbe]() { return releaseOldProbe; });
            return SuccessfulProbe(kOldInstanceId);
        }
        return SuccessfulProbe(kNewInstanceId);
    });

    auto oldRequest = MakeRequest(kOldInstanceId);
    auto newRequest = MakeRequest(kNewInstanceId);
    dcp::worker::v2::RegisterPluginResponse oldResponse;
    dcp::worker::v2::RegisterPluginResponse newResponse;
    std::atomic<bool> newCallStarted{false};
    std::thread oldThread([&]() { rpc.RegisterPlugin(nullptr, &oldRequest, &oldResponse, nullptr); });
    {
        std::unique_lock<std::mutex> lock(probeMutex);
        probeCondition.wait(lock, [&oldProbeEntered]() { return oldProbeEntered; });
    }
    std::thread newThread([&]() {
        newCallStarted.store(true);
        rpc.RegisterPlugin(nullptr, &newRequest, &newResponse, nullptr);
    });
    while (!newCallStarted.load()) {
        std::this_thread::yield();
    }
    {
        std::lock_guard<std::mutex> lock(probeMutex);
        releaseOldProbe = true;
    }
    probeCondition.notify_all();
    oldThread.join();
    newThread.join();

    // C09.1-02 ticket 契约：新请求先提交后，旧请求返回必须 stale/no-op
    EXPECT_FALSE(oldResponse.success());
    ASSERT_TRUE(newResponse.success());
    EXPECT_FALSE(m_directory.Find(kOldInstanceId).has_value());
    EXPECT_TRUE(m_directory.Find(kNewInstanceId).has_value());
}

}  // namespace
}  // namespace dcp
