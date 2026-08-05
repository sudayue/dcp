/**
 * @file PluginDirectoryTest.cpp
 * @brief Plugin 唯一状态权威单元测试
 */

#include <chrono>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "Plugin/PluginDirectory.h"

namespace dcp {
namespace {

worker::RegisterPluginCommand MakeCommand(const std::string& instanceId, const std::string& endpoint,
                                          std::int64_t pluginId = 1001,
                                          worker::PluginKind kind = worker::PluginKind::kHost)
{
    worker::RegisterPluginCommand command;
    command.instanceId = instanceId;
    command.rpcEndpoint = endpoint;
    command.processId = 12345;
    command.protocolVersion = 3;
    command.descriptor.pluginId = pluginId;
    command.descriptor.kind = kind;
    command.descriptor.contractDigest = "digest-" + std::to_string(pluginId);
    command.descriptor.capabilities = {"calculate"};
    if (kind == worker::PluginKind::kModel) {
        command.descriptor.modelInfoJson = R"({"name":"test-model"})";
    }
    return command;
}

TEST(PluginDirectoryTest, RegisterSucceedsWithValidCommand)
{
    PluginDirectory directory;
    const RegisterResult result = directory.Register(MakeCommand("instance-a", "127.0.0.1:9001"));

    ASSERT_EQ(RegisterStatus::kRegistered, result.status);
    EXPECT_EQ("instance-a", result.instance.instanceId);
    EXPECT_EQ("127.0.0.1:9001", result.instance.rpcEndpoint);
    EXPECT_EQ(1U, directory.Count());
}

TEST(PluginDirectoryTest, RegisterIdempotentWithSameCommand)
{
    PluginDirectory directory;
    const auto command = MakeCommand("instance-a", "127.0.0.1:9001");
    ASSERT_EQ(RegisterStatus::kRegistered, directory.Register(command).status);

    const RegisterResult second = directory.Register(command);
    ASSERT_EQ(RegisterStatus::kIdempotent, second.status);
    EXPECT_EQ(1U, directory.Count());
}

TEST(PluginDirectoryTest, RegisterConflictSameInstanceDifferentDescriptor)
{
    PluginDirectory directory;
    ASSERT_EQ(RegisterStatus::kRegistered,
              directory.Register(MakeCommand("instance-a", "127.0.0.1:9001", 1001)).status);

    auto conflicting = MakeCommand("instance-a", "127.0.0.1:9002", 2002);
    const RegisterResult result = directory.Register(conflicting);
    EXPECT_EQ(RegisterStatus::kConflict, result.status);
}

TEST(PluginDirectoryTest, RegisterConflictSameEndpoint)
{
    PluginDirectory directory;
    ASSERT_EQ(RegisterStatus::kRegistered,
              directory.Register(MakeCommand("instance-a", "127.0.0.1:9001", 1001)).status);

    auto conflicting = MakeCommand("instance-b", "127.0.0.1:9001", 2002);
    const RegisterResult result = directory.Register(conflicting);
    EXPECT_EQ(RegisterStatus::kConflict, result.status);
}

TEST(PluginDirectoryTest, RegisterRejectsDifferentStaticIdentityForSamePluginId)
{
    PluginDirectory directory;
    ASSERT_EQ(RegisterStatus::kRegistered,
              directory.Register(MakeCommand("host-instance", "127.0.0.1:9001", 1001)).status);

    const RegisterResult result =
        directory.Register(MakeCommand("model-instance", "127.0.0.1:9002", 1001, worker::PluginKind::kModel));

    EXPECT_EQ(RegisterStatus::kConflict, result.status);
}

TEST(PluginDirectoryTest, RenewSucceedsForLiveInstance)
{
    PluginDirectory directory;
    ASSERT_EQ(RegisterStatus::kRegistered, directory.Register(MakeCommand("instance-a", "127.0.0.1:9001")).status);

    EXPECT_TRUE(directory.Renew("instance-a"));
}

TEST(PluginDirectoryTest, RenewFailsForUnknownInstance)
{
    PluginDirectory directory;
    EXPECT_FALSE(directory.Renew("nonexistent"));
}

TEST(PluginDirectoryTest, UnregisterSucceedsAndReturnsRemoved)
{
    PluginDirectory directory;
    ASSERT_EQ(RegisterStatus::kRegistered, directory.Register(MakeCommand("instance-a", "127.0.0.1:9001")).status);

    auto removed = directory.Unregister("instance-a", worker::PluginRemovalReason::kExplicitUnregister);
    ASSERT_TRUE(removed.has_value());
    EXPECT_EQ("instance-a", removed->instance.instanceId);
    EXPECT_EQ(worker::PluginRemovalReason::kExplicitUnregister, removed->reason);
    EXPECT_EQ(0U, directory.Count());
}

TEST(PluginDirectoryTest, UnregisterFailsForUnknownInstance)
{
    PluginDirectory directory;
    auto removed = directory.Unregister("nonexistent", worker::PluginRemovalReason::kExplicitUnregister);
    EXPECT_FALSE(removed.has_value());
}

TEST(PluginDirectoryTest, EvictWithMatchingToken)
{
    PluginDirectory directory;
    ASSERT_EQ(RegisterStatus::kRegistered, directory.Register(MakeCommand("instance-a", "127.0.0.1:9001")).status);

    auto instance = directory.Find("instance-a");
    ASSERT_TRUE(instance.has_value());
    worker::PluginLeaseToken token{instance->instanceId, instance->rpcEndpoint, instance->leaseDeadline};

    auto removed = directory.Evict(token, worker::PluginRemovalReason::kHealthCheckFailed);
    ASSERT_TRUE(removed.has_value());
    EXPECT_EQ("instance-a", removed->instance.instanceId);
    EXPECT_EQ(worker::PluginRemovalReason::kHealthCheckFailed, removed->reason);
    EXPECT_EQ(0U, directory.Count());
}

TEST(PluginDirectoryTest, EvictWithMismatchingTokenFails)
{
    PluginDirectory directory;
    ASSERT_EQ(RegisterStatus::kRegistered, directory.Register(MakeCommand("instance-a", "127.0.0.1:9001")).status);

    worker::PluginLeaseToken badToken{"instance-a", "127.0.0.1:9999", worker::TimePoint{}};
    auto removed = directory.Evict(badToken, worker::PluginRemovalReason::kHealthCheckFailed);
    EXPECT_FALSE(removed.has_value());
    EXPECT_EQ(1U, directory.Count());
}

TEST(PluginDirectoryTest, RecordHealthSuccessResetsFailures)
{
    PluginDirectory directory;
    ASSERT_EQ(RegisterStatus::kRegistered, directory.Register(MakeCommand("instance-a", "127.0.0.1:9001")).status);

    auto instance = directory.Find("instance-a");
    ASSERT_TRUE(instance.has_value());
    worker::PluginLeaseToken token{instance->instanceId, instance->rpcEndpoint, instance->leaseDeadline};

    EXPECT_TRUE(directory.RecordHealthSuccess(token));
}

TEST(PluginDirectoryTest, RecordHealthFailureRemovesAtThreshold)
{
    PluginDirectory directory;
    ASSERT_EQ(RegisterStatus::kRegistered, directory.Register(MakeCommand("instance-a", "127.0.0.1:9001")).status);

    auto instance = directory.Find("instance-a");
    ASSERT_TRUE(instance.has_value());
    worker::PluginLeaseToken token{instance->instanceId, instance->rpcEndpoint, instance->leaseDeadline};

    // 第一次失败不触发移除（阈值 2）
    auto firstFailure = directory.RecordHealthFailure(token, 2);
    EXPECT_FALSE(firstFailure.has_value());
    EXPECT_EQ(1U, directory.Count());

    // 第二次失败触发移除
    auto secondFailure = directory.RecordHealthFailure(token, 2);
    ASSERT_TRUE(secondFailure.has_value());
    EXPECT_EQ(worker::PluginRemovalReason::kHealthCheckFailed, secondFailure->reason);
    EXPECT_EQ(0U, directory.Count());
}

TEST(PluginDirectoryTest, SelectRoundRobin)
{
    PluginDirectory directory;
    ASSERT_EQ(RegisterStatus::kRegistered, directory.Register(MakeCommand("instance-a", "127.0.0.1:9001")).status);
    ASSERT_EQ(RegisterStatus::kRegistered, directory.Register(MakeCommand("instance-b", "127.0.0.1:9002")).status);

    auto first = directory.Select("host/1001");
    auto second = directory.Select("host/1001");
    ASSERT_TRUE(first.has_value());
    ASSERT_TRUE(second.has_value());
    EXPECT_NE(first->instanceId, second->instanceId);
}

TEST(PluginDirectoryTest, SelectReturnsNulloptForUnknownRoute)
{
    PluginDirectory directory;
    EXPECT_FALSE(directory.Select("host/9999").has_value());
}

TEST(PluginDirectoryTest, CaptureReflectsCurrentLiveInstances)
{
    PluginDirectory directory;
    EXPECT_TRUE(directory.Capture().plugins.empty());

    ASSERT_EQ(RegisterStatus::kRegistered, directory.Register(MakeCommand("instance-a", "127.0.0.1:9001")).status);
    const auto afterRegister = directory.Capture();
    ASSERT_EQ(1U, afterRegister.plugins.size());
    EXPECT_EQ("instance-a", afterRegister.plugins.front().instanceId);

    ASSERT_TRUE(directory.Unregister("instance-a", worker::PluginRemovalReason::kExplicitUnregister).has_value());
    EXPECT_TRUE(directory.Capture().plugins.empty());
}

TEST(PluginDirectoryTest, ClearReturnsAllRemoved)
{
    PluginDirectory directory;
    ASSERT_EQ(RegisterStatus::kRegistered, directory.Register(MakeCommand("instance-a", "127.0.0.1:9001")).status);
    ASSERT_EQ(RegisterStatus::kRegistered, directory.Register(MakeCommand("instance-b", "127.0.0.1:9002")).status);

    auto removed = directory.Clear(worker::PluginRemovalReason::kWorkerStopping);
    EXPECT_EQ(2U, removed.size());
    EXPECT_EQ(0U, directory.Count());
    for (const auto& entry : removed) {
        EXPECT_EQ(worker::PluginRemovalReason::kWorkerStopping, entry.reason);
    }
}

TEST(PluginDirectoryTest, ExpiredInstanceIsAbsentFromCountAndSelect)
{
    auto currentTime = worker::TimePoint{};
    PluginDirectoryOptions options;
    options.defaultLeaseTtl = std::chrono::milliseconds(10);
    options.clockNow = [&currentTime]() { return currentTime; };
    PluginDirectory directory(std::move(options));

    ASSERT_EQ(RegisterStatus::kRegistered, directory.Register(MakeCommand("instance-a", "127.0.0.1:9001")).status);

    currentTime += std::chrono::milliseconds(11);

    EXPECT_EQ(0U, directory.Count());
    EXPECT_FALSE(directory.Select("host/1001").has_value());
}

TEST(PluginDirectoryTest, ExpireReturnsRemovalAndReleasesEndpoint)
{
    auto currentTime = worker::TimePoint{};
    PluginDirectoryOptions options;
    options.defaultLeaseTtl = std::chrono::milliseconds(10);
    options.clockNow = [&currentTime]() { return currentTime; };
    PluginDirectory directory(std::move(options));

    ASSERT_EQ(RegisterStatus::kRegistered, directory.Register(MakeCommand("instance-a", "127.0.0.1:9001")).status);
    currentTime += std::chrono::milliseconds(11);

    const auto removed = directory.Expire();
    ASSERT_EQ(1U, removed.size());
    EXPECT_EQ(worker::PluginRemovalReason::kLeaseExpired, removed.front().reason);
    EXPECT_EQ("instance-a", removed.front().instance.instanceId);
    EXPECT_EQ(RegisterStatus::kRegistered,
              directory.Register(MakeCommand("instance-b", "127.0.0.1:9001", 2002)).status);
}

TEST(PluginDirectoryTest, BuildRouteKeyFormats)
{
    worker::PluginDescriptor hostDescriptor;
    hostDescriptor.pluginId = 1001;
    hostDescriptor.kind = worker::PluginKind::kHost;
    EXPECT_EQ("host/1001", PluginDirectory::BuildRouteKey(hostDescriptor));

    worker::PluginDescriptor modelDescriptor;
    modelDescriptor.pluginId = 7;
    modelDescriptor.kind = worker::PluginKind::kModel;
    EXPECT_EQ("model/7", PluginDirectory::BuildRouteKey(modelDescriptor));
}

}  // namespace
}  // namespace dcp
