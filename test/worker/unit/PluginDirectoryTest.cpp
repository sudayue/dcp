/**
 * @file PluginDirectoryTest.cpp
 * @brief Plugin v2 runtime 目录测试
 */

#include <chrono>
#include <string>

#include <gtest/gtest.h>

#include "Plugin/PluginDirectory.h"

namespace dcp {
namespace {

worker::RegisterPluginCommand MakeCommand(const std::string& instanceId, const std::string& endpoint,
                                          const std::string& subtype = "acoustic", std::int64_t id = 12)
{
    worker::RegisterPluginCommand command;
    command.descriptor.identity = {{PluginType::kModel, subtype, id}, "Bellhop 声场模型"};
    command.instanceId = instanceId;
    command.rpcEndpoint = endpoint;
    command.protocolVersion = 2;
    return command;
}

TEST(PluginDirectoryTest, VerifiedRuntimeCanBeSelectedAndTouched)
{
    PluginDirectory directory;
    ASSERT_TRUE(directory.ReplaceVerified(MakeCommand("instance-a", "127.0.0.1:9200")).IsSuccess());

    const auto target = directory.Select("model/acoustic/12");
    ASSERT_TRUE(target.has_value());
    EXPECT_EQ("instance-a", target->instanceId);
    EXPECT_TRUE(directory.Touch({"127.0.0.1:9200", "instance-a"}));
}

TEST(PluginDirectoryTest, ReusedEndpointReplacesOnlySamePluginKey)
{
    PluginDirectory directory;
    ASSERT_TRUE(directory.ReplaceVerified(MakeCommand("instance-old", "127.0.0.1:9200")).IsSuccess());
    const auto replacement = directory.ReplaceVerified(MakeCommand("instance-new", "127.0.0.1:9200"));
    ASSERT_TRUE(replacement.IsSuccess());
    ASSERT_TRUE(replacement.replaced.has_value());
    EXPECT_EQ("instance-old", replacement.replaced->instance.instanceId);

    const auto conflict = directory.ReplaceVerified(MakeCommand("other", "127.0.0.1:9200", "other"));
    EXPECT_EQ(RegisterStatus::kConflict, conflict.status);
}

TEST(PluginDirectoryTest, StaleTokenCannotTouchOrRemoveReplacement)
{
    PluginDirectory directory;
    ASSERT_TRUE(directory.ReplaceVerified(MakeCommand("instance-old", "127.0.0.1:9200")).IsSuccess());
    ASSERT_TRUE(directory.ReplaceVerified(MakeCommand("instance-new", "127.0.0.1:9200")).IsSuccess());

    const worker::RuntimeToken stale{"127.0.0.1:9200", "instance-old"};
    EXPECT_FALSE(directory.Touch(stale));
    EXPECT_FALSE(directory.Remove(stale, worker::PluginRemovalReason::kHeartbeatTimeout).has_value());
    EXPECT_TRUE(directory.Find("instance-new").has_value());
}

TEST(PluginDirectoryTest, LegacyMetadataOnlyEnrichesVerifiedRuntime)
{
    PluginDirectory directory;
    auto command = MakeCommand("instance-a", "127.0.0.1:9200");
    EXPECT_EQ(RegisterStatus::kInvalid, directory.EnrichLegacyMetadata(command).status);
    ASSERT_TRUE(directory.ReplaceVerified(command).IsSuccess());
    command.descriptor.contractDigest = "sha256:digest";
    command.descriptor.modelInfoJson = "{}";
    command.descriptor.capabilities = {"bellhop"};
    command.processId = 42;

    const auto enriched = directory.EnrichLegacyMetadata(command);
    EXPECT_EQ(RegisterStatus::kRegistered, enriched.status);
    ASSERT_TRUE(directory.Find("instance-a").has_value());
    EXPECT_EQ("sha256:digest", directory.Find("instance-a")->descriptor.contractDigest);
}

TEST(PluginDirectoryTest, HeartbeatTimeoutRemovesRuntime)
{
    auto now = worker::TimePoint{};
    PluginDirectoryOptions options;
    options.heartbeatTimeout = std::chrono::milliseconds(10);
    options.clockNow = [&now]() { return now; };
    PluginDirectory directory(options);
    ASSERT_TRUE(directory.ReplaceVerified(MakeCommand("instance-a", "127.0.0.1:9200")).IsSuccess());

    now += std::chrono::milliseconds(11);
    const auto removed = directory.Expire();
    ASSERT_EQ(1U, removed.size());
    EXPECT_EQ(worker::PluginRemovalReason::kHeartbeatTimeout, removed.front().reason);
    EXPECT_EQ(0U, directory.Count());
}

TEST(PluginDirectoryTest, RoundRobinSelectsLiveInstances)
{
    PluginDirectory directory;
    ASSERT_TRUE(directory.ReplaceVerified(MakeCommand("instance-a", "127.0.0.1:9200")).IsSuccess());
    ASSERT_TRUE(directory.ReplaceVerified(MakeCommand("instance-b", "127.0.0.1:9201")).IsSuccess());

    EXPECT_NE(directory.Select("model/acoustic/12")->instanceId, directory.Select("model/acoustic/12")->instanceId);
}

}  // namespace
}  // namespace dcp
