/**
 * @file PluginServiceTest.cpp
 * @brief Plugin v2 目录业务入口测试
 */

#include <atomic>
#include <chrono>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "Plugin/PluginClient.h"
#include "Plugin/PluginDirectory.h"
#include "Plugin/PluginService.h"

namespace dcp {
namespace {

worker::RegisterPluginCommand MakeCommand(const std::string& instanceId, const std::string& endpoint)
{
    worker::RegisterPluginCommand command;
    command.descriptor.identity = {{PluginType::kHost, "", 1001}, "测试 Host"};
    command.instanceId = instanceId;
    command.rpcEndpoint = endpoint;
    return command;
}

TEST(PluginServiceTest, LifecycleIsIdempotent)
{
    PluginDirectory directory;
    PluginClient client;
    PluginService service({}, directory, client);
    EXPECT_EQ(PluginServiceState::kCreated, service.GetState());
    EXPECT_TRUE(service.Start());
    EXPECT_TRUE(service.Start());
    service.Stop();
    service.Stop();
    EXPECT_EQ(PluginServiceState::kStopped, service.GetState());
}

TEST(PluginServiceTest, VerifiedRuntimeIsSelectableAndReported)
{
    PluginDirectory directory;
    PluginClient client;
    PluginService service({}, directory, client);
    ASSERT_TRUE(service.ReplaceVerified(MakeCommand("instance-a", "127.0.0.1:9001")).IsSuccess());

    const auto target = service.Select("host/1001");
    ASSERT_TRUE(target.has_value());
    EXPECT_EQ("instance-a", target->instanceId);
    EXPECT_EQ(1U, service.CaptureProjection().plugins.size());
}

TEST(PluginServiceTest, ReplaceAndEvictEmitChangeCallbacks)
{
    PluginDirectory directory;
    PluginClient client;
    std::vector<worker::PluginRemoved> removed;
    int changed = 0;
    PluginServiceOptions options;
    options.removedCallback = [&removed](const worker::PluginRemoved& event) { removed.push_back(event); };
    options.algorithmsChangedCallback = [&changed]() { ++changed; };
    PluginService service(options, directory, client);
    ASSERT_TRUE(service.ReplaceVerified(MakeCommand("instance-old", "127.0.0.1:9001")).IsSuccess());
    ASSERT_TRUE(service.ReplaceVerified(MakeCommand("instance-new", "127.0.0.1:9001")).IsSuccess());
    ASSERT_TRUE(
        service.Evict({"127.0.0.1:9001", "instance-new"}, worker::PluginRemovalReason::kRuntimeReplaced).has_value());

    ASSERT_EQ(2U, removed.size());
    EXPECT_EQ("instance-old", removed.front().instance.instanceId);
    EXPECT_EQ(3, changed);
}

TEST(PluginServiceTest, StaleTouchAndEvictionCannotAffectReplacement)
{
    PluginDirectory directory;
    PluginClient client;
    PluginService service({}, directory, client);
    ASSERT_TRUE(service.ReplaceVerified(MakeCommand("instance-old", "127.0.0.1:9001")).IsSuccess());
    ASSERT_TRUE(service.ReplaceVerified(MakeCommand("instance-new", "127.0.0.1:9001")).IsSuccess());

    EXPECT_FALSE(service.Touch({"127.0.0.1:9001", "instance-old"}));
    EXPECT_FALSE(
        service.Evict({"127.0.0.1:9001", "instance-old"}, worker::PluginRemovalReason::kCalculateTransportFailed)
            .has_value());
    EXPECT_TRUE(service.Select("host/1001").has_value());
}

TEST(PluginServiceTest, HeartbeatExpiryLoopRemovesAndNotifies)
{
    PluginDirectoryOptions directoryOptions;
    directoryOptions.heartbeatTimeout = std::chrono::milliseconds(20);
    PluginDirectory directory(directoryOptions);
    PluginClient client;
    std::atomic<int> removed{0};
    PluginServiceOptions options;
    options.expirySweepInterval = std::chrono::milliseconds(5);
    options.removedCallback = [&removed](const worker::PluginRemoved& event) {
        if (event.reason == worker::PluginRemovalReason::kHeartbeatTimeout) {
            removed.fetch_add(1, std::memory_order_relaxed);
        }
    };
    PluginService service(options, directory, client);
    ASSERT_TRUE(service.ReplaceVerified(MakeCommand("instance-a", "127.0.0.1:9001")).IsSuccess());
    ASSERT_TRUE(service.Start());
    for (int attempt = 0; attempt < 100 && removed.load(std::memory_order_relaxed) == 0; ++attempt) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    service.Stop();
    EXPECT_EQ(1, removed.load(std::memory_order_relaxed));
    EXPECT_EQ(0U, service.PluginCount());
}

}  // namespace
}  // namespace dcp
