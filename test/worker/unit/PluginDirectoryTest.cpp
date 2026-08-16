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
    command.identity = {{PluginType::kModel, subtype, id}, "Bellhop 声场模型"};
    command.sessionId = sessionId;
    command.rpcEndpoint = endpoint;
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

TEST(PluginDirectoryTest, IncompleteIdentityIsRejectedBeforeEnrichment)
{
    PluginDirectory directory;
    auto command = MakeCommand("instance-a", "127.0.0.1:9200");
    command.identity.name.clear();
    EXPECT_EQ(RegisterStatus::kInvalid, directory.ReplaceVerified(command).status);
    EXPECT_FALSE(directory.Find("instance-a").has_value());

    command.identity.name = "Bellhop 声场模型";
    command.identity.key.subtype.clear();
    ASSERT_TRUE(directory.ReplaceVerified(command).IsSuccess());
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

TEST(PluginDirectoryTest, IdempotentDuplicateKeepsIdentityAndRefreshesHeartbeat)
{
    PluginDirectory directory;
    ASSERT_TRUE(directory.ReplaceVerified(MakeCommand("instance-a", "127.0.0.1:9200")).IsSuccess());
    const auto before = directory.Find("instance-a");
    ASSERT_TRUE(before.has_value());

    const auto result = directory.ReplaceVerified(MakeCommand("instance-a", "127.0.0.1:9200"));
    EXPECT_EQ(RegisterStatus::kIdempotent, result.status);
    const auto after = directory.Find("instance-a");
    ASSERT_TRUE(after.has_value());
    EXPECT_EQ(before->identity.key.subtype, after->identity.key.subtype);
    EXPECT_EQ(before->identity.name, after->identity.name);
    EXPECT_EQ(before->sessionId, after->sessionId);
    EXPECT_GT(after->heartbeatDeadline, before->heartbeatDeadline);
}

TEST(PluginDirectoryTest, SameKeyDifferentNameConflictIsRejectedWithoutMutation)
{
    PluginDirectory directory;
    ASSERT_TRUE(directory.ReplaceVerified(MakeCommand("instance-a", "127.0.0.1:9200")).IsSuccess());

    auto conflicting = MakeCommand("instance-b", "127.0.0.1:9201");
    conflicting.identity.name = "另一个名字";
    EXPECT_EQ(RegisterStatus::kConflict, directory.ReplaceVerified(conflicting).status);

    const auto instance = directory.Find("instance-a");
    ASSERT_TRUE(instance.has_value());
    EXPECT_EQ("Bellhop 声场模型", instance->identity.name);
    EXPECT_FALSE(directory.Find("instance-b").has_value());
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
