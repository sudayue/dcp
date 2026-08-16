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

worker::RegisterPluginCommand MakeCommand(const std::string& sessionId, const std::string& endpoint,
                                          const std::string& subtype = "acoustic", std::int64_t id = 12)
{
    worker::RegisterPluginCommand command;
    command.descriptor.identity = {{PluginType::kModel, subtype, id}, "Bellhop 声场模型"};
    command.sessionId = sessionId;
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
    EXPECT_EQ("instance-a", target->sessionId);
    EXPECT_TRUE(directory.Touch({"127.0.0.1:9200", "instance-a"}));
}

TEST(PluginDirectoryTest, ReusedEndpointReplacesOnlySamePluginKey)
{
    PluginDirectory directory;
    ASSERT_TRUE(directory.ReplaceVerified(MakeCommand("instance-old", "127.0.0.1:9200")).IsSuccess());
    const auto replacement = directory.ReplaceVerified(MakeCommand("instance-new", "127.0.0.1:9200"));
    ASSERT_TRUE(replacement.IsSuccess());
    ASSERT_TRUE(replacement.replaced.has_value());
    EXPECT_EQ("instance-old", replacement.replaced->instance.sessionId);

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

    EXPECT_NE(directory.Select("model/acoustic/12")->sessionId, directory.Select("model/acoustic/12")->sessionId);
}

TEST(PluginDirectoryTest, FeederCannotMutateIdentityOrRefreshHeartbeat)
{
    PluginDirectory directory;
    ASSERT_TRUE(directory.ReplaceVerified(MakeCommand("instance-a", "127.0.0.1:9200")).IsSuccess());
    const auto before = directory.Find("instance-a");
    ASSERT_TRUE(before.has_value());

    worker::RegisterPluginCommand legacy = MakeCommand("instance-a", "127.0.0.1:9200");
    legacy.descriptor.identity.name.clear();
    legacy.descriptor.identity.key.subtype.clear();
    legacy.descriptor.contractDigest = "sha256:digest";
    legacy.descriptor.modelInfoJson = "{}";
    legacy.descriptor.capabilities = {"bellhop"};
    legacy.processId = 42;
    legacy.protocolVersion = 0;

    const auto enriched = directory.EnrichLegacyMetadata(legacy);
    EXPECT_EQ(RegisterStatus::kRegistered, enriched.status);
    const auto after = directory.Find("instance-a");
    ASSERT_TRUE(after.has_value());
    EXPECT_EQ(before->descriptor.identity.key.subtype, after->descriptor.identity.key.subtype);
    EXPECT_EQ(before->descriptor.identity.name, after->descriptor.identity.name);
    EXPECT_EQ(before->sessionId, after->sessionId);
    EXPECT_EQ(before->heartbeatDeadline, after->heartbeatDeadline);
    EXPECT_EQ("sha256:digest", after->descriptor.contractDigest);
    EXPECT_TRUE(after->descriptor.capabilities.empty() == false);
    EXPECT_EQ(42, after->processId);
}

TEST(PluginDirectoryTest, FeederWithConflictingNameIsRejectedWithoutMutation)
{
    PluginDirectory directory;
    ASSERT_TRUE(directory.ReplaceVerified(MakeCommand("instance-a", "127.0.0.1:9200")).IsSuccess());

    worker::RegisterPluginCommand legacy = MakeCommand("instance-a", "127.0.0.1:9200");
    legacy.descriptor.identity.name = "另一个名字";
    legacy.descriptor.contractDigest = "sha256:digest";

    EXPECT_EQ(RegisterStatus::kConflict, directory.EnrichLegacyMetadata(legacy).status);
    const auto instance = directory.Find("instance-a");
    ASSERT_TRUE(instance.has_value());
    EXPECT_EQ("Bellhop 声场模型", instance->descriptor.identity.name);
    EXPECT_TRUE(instance->descriptor.contractDigest.empty());
    EXPECT_TRUE(instance->descriptor.capabilities.empty());
}

TEST(PluginDirectoryTest, TimeoutSweepRemovesOnlyExpiredSession)
{
    auto now = worker::TimePoint{};
    PluginDirectoryOptions options;
    options.heartbeatTimeout = std::chrono::milliseconds(10);
    options.clockNow = [&now]() { return now; };
    PluginDirectory directory(options);
    ASSERT_TRUE(directory.ReplaceVerified(MakeCommand("instance-a", "127.0.0.1:9200")).IsSuccess());
    now += std::chrono::milliseconds(5);
    ASSERT_TRUE(directory.ReplaceVerified(MakeCommand("instance-b", "127.0.0.1:9201")).IsSuccess());

    now += std::chrono::milliseconds(6);
    const auto removed = directory.Expire();
    ASSERT_EQ(1U, removed.size());
    EXPECT_EQ("instance-a", removed.front().instance.sessionId);
    EXPECT_EQ(worker::PluginRemovalReason::kHeartbeatTimeout, removed.front().reason);
    EXPECT_TRUE(directory.Find("instance-b").has_value());
}

}  // namespace
}  // namespace dcp
