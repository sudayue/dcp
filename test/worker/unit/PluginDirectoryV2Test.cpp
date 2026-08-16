/**
 * @file PluginDirectoryV2Test.cpp
 * @brief PluginDirectory v2 runtime token 与 endpoint owner 不变量测试
 */

#include <chrono>
#include <string>

#include <gtest/gtest.h>

#include "Plugin/PluginDirectory.h"

namespace dcp {
namespace {

worker::RegisterPluginCommand MakeVerifiedCommand(const std::string& instanceId, const std::string& endpoint,
                                                  PluginType type = PluginType::kModel,
                                                  const std::string& subtype = "acoustic", std::int64_t id = 12)
{
    worker::RegisterPluginCommand command;
    command.descriptor.identity = {{type, subtype, id}, "Bellhop 声场模型"};
    command.instanceId = instanceId;
    command.rpcEndpoint = endpoint;
    return command;
}

TEST(PluginDirectoryV2Test, SameEndpointAndPluginKeyReplacesRuntimeInstance)
{
    PluginDirectory directory;
    const auto first = directory.ReplaceVerified(MakeVerifiedCommand("instance-old", "127.0.0.1:9200"));
    ASSERT_TRUE(first.IsSuccess());

    const auto replacement = directory.ReplaceVerified(MakeVerifiedCommand("instance-new", "127.0.0.1:9200"));

    ASSERT_TRUE(replacement.IsSuccess());
    ASSERT_TRUE(replacement.replaced.has_value());
    EXPECT_EQ(replacement.replaced->instance.instanceId, "instance-old");
    EXPECT_FALSE(directory.Find("instance-old").has_value());
    ASSERT_TRUE(directory.Find("instance-new").has_value());
}

TEST(PluginDirectoryV2Test, EndpointOwnerSurvivesRuntimeRemoval)
{
    PluginDirectory directory;
    ASSERT_TRUE(directory.ReplaceVerified(MakeVerifiedCommand("instance-old", "127.0.0.1:9200")).IsSuccess());
    ASSERT_TRUE(directory.Remove({"127.0.0.1:9200", "instance-old"}, worker::PluginRemovalReason::kHealthCheckFailed)
                    .has_value());

    auto differentPlugin = MakeVerifiedCommand("instance-other", "127.0.0.1:9200", PluginType::kModel, "route", 12);
    const auto rejected = directory.ReplaceVerified(differentPlugin);

    EXPECT_EQ(rejected.status, RegisterStatus::kConflict);
    EXPECT_EQ(directory.Count(), 0U);
}

TEST(PluginDirectoryV2Test, StaleHeartbeatAndRemoveCannotAffectReplacement)
{
    PluginDirectory directory;
    const worker::RuntimeToken oldToken{"127.0.0.1:9200", "instance-old"};
    const worker::RuntimeToken newToken{"127.0.0.1:9200", "instance-new"};
    ASSERT_TRUE(directory.ReplaceVerified(MakeVerifiedCommand(oldToken.instanceId, oldToken.rpcEndpoint)).IsSuccess());
    ASSERT_TRUE(directory.ReplaceVerified(MakeVerifiedCommand(newToken.instanceId, newToken.rpcEndpoint)).IsSuccess());

    EXPECT_FALSE(directory.Touch(oldToken));
    EXPECT_FALSE(directory.RecordHealthFailure(oldToken, 1).has_value());
    EXPECT_FALSE(directory.Remove(oldToken, worker::PluginRemovalReason::kExecutionQueryFailed).has_value());
    EXPECT_TRUE(directory.Touch(newToken));
    EXPECT_TRUE(directory.Find("instance-new").has_value());
}

TEST(PluginDirectoryV2Test, TimeoutTokenCannotRemoveNewRuntimeAtReusedEndpoint)
{
    auto currentTime = worker::TimePoint{};
    PluginDirectoryOptions options;
    options.defaultLeaseTtl = std::chrono::milliseconds(10);
    options.clockNow = [&currentTime]() { return currentTime; };
    PluginDirectory directory(std::move(options));

    const worker::RuntimeToken oldToken{"127.0.0.1:9200", "instance-old"};
    ASSERT_TRUE(directory.ReplaceVerified(MakeVerifiedCommand(oldToken.instanceId, oldToken.rpcEndpoint)).IsSuccess());
    currentTime += std::chrono::milliseconds(11);
    ASSERT_EQ(directory.Expire().size(), 1U);
    ASSERT_TRUE(directory.ReplaceVerified(MakeVerifiedCommand("instance-new", oldToken.rpcEndpoint)).IsSuccess());

    EXPECT_FALSE(directory.Remove(oldToken, worker::PluginRemovalReason::kLeaseExpired).has_value());
    EXPECT_TRUE(directory.Find("instance-new").has_value());
}

TEST(PluginDirectoryV2Test, V2IdentityUpgradesLegacyRegistrationWithoutDroppingMetadata)
{
    PluginDirectory directory;
    auto legacy = MakeVerifiedCommand("instance-a", "127.0.0.1:9200", PluginType::kModel, "", 12);
    legacy.descriptor.identity.name.clear();
    legacy.descriptor.contractDigest = "sha256:legacy";
    legacy.descriptor.modelInfoJson = R"({"name":"bellhop"})";
    legacy.descriptor.capabilities = {"calculate"};
    ASSERT_TRUE(directory.ReplaceVerified(legacy).IsSuccess());

    const auto upgraded = directory.ReplaceVerified(
        MakeVerifiedCommand("instance-a", "127.0.0.1:9200", PluginType::kModel, "acoustic", 12));

    ASSERT_EQ(upgraded.status, RegisterStatus::kRegistered);
    const auto instance = directory.Find("instance-a");
    ASSERT_TRUE(instance.has_value());
    EXPECT_EQ(instance->descriptor.identity.key.subtype, "acoustic");
    EXPECT_EQ(instance->descriptor.identity.name, "Bellhop 声场模型");
    EXPECT_EQ(instance->descriptor.contractDigest, "sha256:legacy");
    EXPECT_TRUE(directory.Select("model/acoustic/12").has_value());
    EXPECT_FALSE(directory.Select("model/12").has_value());
}

}  // namespace
}  // namespace dcp
