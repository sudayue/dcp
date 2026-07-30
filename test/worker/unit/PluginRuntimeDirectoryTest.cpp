/**
 * @file PluginRuntimeDirectoryTest.cpp
 * @brief Plugin 实时目录单元测试
 */

#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "Plugin/PluginRuntimeDirectory.h"

namespace dcp {
namespace {

PluginRegistrationClaim MakeClaim(std::string routeKey, std::string instanceId, int port, std::int64_t pluginId = 1001)
{
    PluginRegistrationClaim claim;
    claim.routeKey = std::move(routeKey);
    claim.instanceId = std::move(instanceId);
    claim.advertisedEndpoint = "127.0.0.1:" + std::to_string(port);
    claim.pluginVersion = "1.0.0";
    const bool isHost = claim.routeKey.rfind("host/", 0) == 0;
    claim.pluginType = isHost ? "host" : "model";
    claim.metadataDigest = "digest-" + claim.routeKey;
    claim.modelInfo = isHost ? "" : "{}";
    claim.port = port;
    claim.pluginId = pluginId;
    claim.functions = {"calculate"};
    claim.leaseTtl = std::chrono::milliseconds(10);
    return claim;
}

TEST(PluginRuntimeDirectoryTest, UnregisterRemovesExactChannelAndPublishesEvent)
{
    PluginRuntimeDirectory directory;
    const PluginRegistrationResult registration = directory.Register(MakeClaim("host/1001", "instance-a", 9001));
    ASSERT_TRUE(registration.IsSuccess());
    ASSERT_NE(nullptr, directory.GetOrCreateChannel(registration.route));
    ASSERT_EQ(1U, directory.ChannelCount());

    std::vector<PluginRemovedEvent> removedEvents;
    directory.SetRemovedCallback([&removedEvents](const PluginRemovedEvent& event) { removedEvents.push_back(event); });

    ASSERT_TRUE(directory.Unregister("host/1001", "instance-a"));
    EXPECT_EQ(0U, directory.ChannelCount());
    ASSERT_EQ(1U, removedEvents.size());
    EXPECT_EQ("instance-a", removedEvents.front().route.instanceId);
    EXPECT_EQ(PluginRemovalReason::kExplicitUnregister, removedEvents.front().reason);
}

TEST(PluginRuntimeDirectoryTest, ExpiredInstanceIsAbsentFromCountAndIndexes)
{
    auto currentTime = std::chrono::steady_clock::time_point{};
    PluginRuntimeDirectory directory({[&currentTime]() { return currentTime; }});
    ASSERT_TRUE(directory.Register(MakeClaim("model/7", "instance-a", 9001, 7)).IsSuccess());

    currentTime += std::chrono::milliseconds(11);

    EXPECT_EQ(0U, directory.Count());
    EXPECT_TRUE(directory.ListAll().empty());
    EXPECT_FALSE(directory.FindRouteKeyByFunction("calculate").has_value());
    EXPECT_FALSE(directory.ResolveModelRouteKey(7).has_value());
}

TEST(PluginRuntimeDirectoryTest, ExpiredDescriptorDoesNotBlockFreshRegistration)
{
    auto currentTime = std::chrono::steady_clock::time_point{};
    PluginRuntimeDirectory directory({[&currentTime]() { return currentTime; }});
    ASSERT_TRUE(directory.Register(MakeClaim("host/1001", "instance-old", 9001)).IsSuccess());
    std::vector<PluginRemovedEvent> removedEvents;
    directory.SetRemovedCallback([&removedEvents](const PluginRemovedEvent& event) { removedEvents.push_back(event); });

    currentTime += std::chrono::milliseconds(11);
    PluginRegistrationClaim replacement = MakeClaim("host/1001", "instance-new", 9002);
    replacement.pluginVersion = "2.0.0";
    replacement.metadataDigest = "replacement-digest";
    const PluginRegistrationResult registration = directory.Register(replacement);

    ASSERT_TRUE(registration.IsSuccess());
    EXPECT_EQ("instance-new", registration.route.instanceId);
    ASSERT_EQ(1U, removedEvents.size());
    EXPECT_EQ(PluginRemovalReason::kLeaseExpired, removedEvents.front().reason);
}

TEST(PluginRuntimeDirectoryTest, RemovingOneInstanceKeepsSharedRoute)
{
    PluginRuntimeDirectory directory;
    ASSERT_TRUE(directory.Register(MakeClaim("host/1001", "instance-a", 9001)).IsSuccess());
    ASSERT_TRUE(directory.Register(MakeClaim("host/1001", "instance-b", 9002)).IsSuccess());

    ASSERT_TRUE(directory.Unregister("host/1001", "instance-a"));

    EXPECT_EQ(1U, directory.Count());
    const auto route = directory.FindRoute("host/1001");
    ASSERT_TRUE(route.has_value());
    EXPECT_EQ("instance-b", route->instanceId);
    EXPECT_EQ(std::optional<std::string>("host/1001"), directory.FindRouteKeyByFunction("calculate"));
}

TEST(PluginRuntimeDirectoryTest, SnapshotGenerationAdvancesOnlyWithDirectoryContent)
{
    PluginRuntimeDirectory directory;
    const PluginDirectorySnapshot emptySnapshot = directory.RefreshAndCaptureSnapshot();
    EXPECT_TRUE(emptySnapshot.routes.empty());

    const PluginRegistrationClaim claim = MakeClaim("host/1001", "instance-a", 9001);
    ASSERT_EQ(PluginRegistrationStatus::kRegistered, directory.Register(claim).status);
    const PluginDirectorySnapshot registeredSnapshot = directory.RefreshAndCaptureSnapshot();
    ASSERT_EQ(1U, registeredSnapshot.routes.size());
    EXPECT_GT(registeredSnapshot.sourceGeneration, emptySnapshot.sourceGeneration);

    ASSERT_EQ(PluginRegistrationStatus::kIdempotent, directory.Register(claim).status);
    EXPECT_EQ(registeredSnapshot.sourceGeneration, directory.RefreshAndCaptureSnapshot().sourceGeneration);

    ASSERT_TRUE(directory.Unregister("host/1001", "instance-a"));
    const PluginDirectorySnapshot removedSnapshot = directory.RefreshAndCaptureSnapshot();
    EXPECT_TRUE(removedSnapshot.routes.empty());
    EXPECT_GT(removedSnapshot.sourceGeneration, registeredSnapshot.sourceGeneration);
}

TEST(PluginRuntimeDirectoryTest, ConcurrentChannelCreationPublishesSingleEntry)
{
    constexpr int kThreadCount = 16;
    PluginRuntimeDirectory directory;
    const PluginRegistrationResult registration = directory.Register(MakeClaim("host/1001", "instance-a", 9001));
    ASSERT_TRUE(registration.IsSuccess());
    std::vector<std::shared_ptr<PluginChannelEntry>> channels(kThreadCount);
    std::vector<std::thread> threads;
    threads.reserve(kThreadCount);

    for (int index = 0; index < kThreadCount; ++index) {
        threads.emplace_back([&directory, &registration, &channels, index]() {
            channels[index] = directory.GetOrCreateChannel(registration.route);
        });
    }
    for (auto& thread : threads) {
        thread.join();
    }

    ASSERT_NE(nullptr, channels.front());
    for (const auto& channel : channels) {
        EXPECT_EQ(channels.front(), channel);
    }
    EXPECT_EQ(1U, directory.ChannelCount());
}

}  // namespace
}  // namespace dcp
