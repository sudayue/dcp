/**
 * @file PluginDirectoryTest.cpp
 * @brief Plugin v2 runtime 目录测试
 */

#include <atomic>
#include <chrono>
#include <string>
#include <thread>

#include <gtest/gtest.h>

#include "Plugin/PluginDirectory.h"

namespace dcp {
namespace {

execution_contract::RouteKey Route(std::string_view value)
{
    return *execution_contract::RouteKey::Parse(value);
}

worker::RegisterPluginCommand MakeCommand(const std::string& instanceId, const std::string& endpoint,
                                          const std::string& subtype = "acoustic", std::int64_t id = 12)
{
    worker::RegisterPluginCommand command;
    command.identity = {{PluginType::kModel, subtype, id}, "Bellhop 声场模型"};
    command.instanceId = instanceId;
    command.rpcEndpoint = endpoint;
    return command;
}

TEST(PluginDirectoryTest, VerifiedRuntimeCanBeSelectedAndTouched)
{
    PluginDirectory directory;
    ASSERT_TRUE(directory.ReplaceVerified(MakeCommand("instance-a", "127.0.0.1:9200")).IsSuccess());

    const auto target = directory.Select(Route("model/acoustic/12"));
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

TEST(PluginDirectoryTest, EmptySubtypeDoesNotAliasNamedSubtype)
{
    PluginDirectory directory;
    ASSERT_TRUE(directory.ReplaceVerified(MakeCommand("instance-old", "127.0.0.1:9200", "")).IsSuccess());

    const auto conflict = directory.ReplaceVerified(MakeCommand("instance-new", "127.0.0.1:9200", "acoustic"));
    EXPECT_EQ(RegisterStatus::kConflict, conflict.status);
    EXPECT_TRUE(directory.Find("instance-old").has_value());
    EXPECT_FALSE(directory.Find("instance-new").has_value());
}

TEST(PluginDirectoryTest, SameInstanceIdCannotChangePluginKey)
{
    PluginDirectory directory;
    ASSERT_TRUE(directory.ReplaceVerified(MakeCommand("instance-a", "127.0.0.1:9200", "")).IsSuccess());

    const auto conflict = directory.ReplaceVerified(MakeCommand("instance-a", "127.0.0.1:9200", "acoustic"));
    EXPECT_EQ(RegisterStatus::kConflict, conflict.status);

    const auto instance = directory.Find("instance-a");
    ASSERT_TRUE(instance.has_value());
    EXPECT_TRUE(instance->identity.key.subtype.empty());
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

TEST(PluginDirectoryTest, IncompleteIdentityIsRejected)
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

    EXPECT_NE(directory.Select(Route("model/acoustic/12"))->instanceId,
              directory.Select(Route("model/acoustic/12"))->instanceId);
}

TEST(PluginDirectoryTest, RouteBucketsRemainIsolatedAcrossRemoveAndClear)
{
    PluginDirectory directory;
    ASSERT_TRUE(directory.ReplaceVerified(MakeCommand("instance-a", "127.0.0.1:9200")).IsSuccess());
    ASSERT_TRUE(directory.ReplaceVerified(MakeCommand("instance-b", "127.0.0.1:9201")).IsSuccess());
    ASSERT_TRUE(directory.ReplaceVerified(MakeCommand("instance-c", "127.0.0.1:9202", "acoustic", 99)).IsSuccess());

    EXPECT_EQ("instance-a", directory.Select(Route("model/acoustic/12"))->instanceId);
    EXPECT_EQ("instance-b", directory.Select(Route("model/acoustic/12"))->instanceId);
    EXPECT_EQ("instance-c", directory.Select(Route("model/acoustic/99"))->instanceId);

    ASSERT_TRUE(
        directory.Remove({"127.0.0.1:9201", "instance-b"}, worker::PluginRemovalReason::kWorkerStopping).has_value());
    EXPECT_EQ("instance-a", directory.Select(Route("model/acoustic/12"))->instanceId);
    EXPECT_EQ(2U, directory.Clear(worker::PluginRemovalReason::kWorkerStopping).size());
    EXPECT_FALSE(directory.Select(Route("model/acoustic/12")).has_value());
    EXPECT_FALSE(directory.Select(Route("model/acoustic/99")).has_value());
}

TEST(PluginDirectoryTest, UnsweptExpiredMemberIsIgnoredDuringRoundRobin)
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
    EXPECT_EQ("instance-b", directory.Select(Route("model/acoustic/12"))->instanceId);
    EXPECT_EQ("instance-b", directory.Select(Route("model/acoustic/12"))->instanceId);
    ASSERT_EQ(1U, directory.Expire().size());
    EXPECT_EQ("instance-b", directory.Select(Route("model/acoustic/12"))->instanceId);
}

TEST(PluginDirectoryTest, SelectionAndEndpointReplacementRemainAtomic)
{
    PluginDirectory directory;
    const std::string endpoint = "127.0.0.1:9200";
    ASSERT_TRUE(directory.ReplaceVerified(MakeCommand("instance-0", endpoint)).IsSuccess());
    std::atomic<bool> finished{false};
    std::atomic<bool> observedInvalidTarget{false};
    std::thread selector([&]() {
        while (!finished.load(std::memory_order_acquire)) {
            const auto target = directory.Select(Route("model/acoustic/12"));
            if (!target.has_value() || target->rpcEndpoint != endpoint || target->instanceId.empty()) {
                observedInvalidTarget.store(true, std::memory_order_release);
                return;
            }
        }
    });

    bool replacementsSucceeded = true;
    for (int instanceNumber = 1; instanceNumber <= 200; ++instanceNumber) {
        if (!directory.ReplaceVerified(MakeCommand("instance-" + std::to_string(instanceNumber), endpoint))
                 .IsSuccess()) {
            replacementsSucceeded = false;
            break;
        }
    }
    finished.store(true, std::memory_order_release);
    selector.join();

    EXPECT_TRUE(replacementsSucceeded);
    EXPECT_FALSE(observedInvalidTarget.load(std::memory_order_acquire));
    const auto finalTarget = directory.Select(Route("model/acoustic/12"));
    ASSERT_TRUE(finalTarget.has_value());
    EXPECT_EQ("instance-200", finalTarget->instanceId);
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
    EXPECT_EQ(before->instanceId, after->instanceId);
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
    EXPECT_EQ("instance-a", removed.front().instance.instanceId);
    EXPECT_EQ(worker::PluginRemovalReason::kHeartbeatTimeout, removed.front().reason);
    EXPECT_TRUE(directory.Find("instance-b").has_value());
}

TEST(PluginDirectoryTest, RemovedEndpointCanBeReusedByDifferentPluginKey)
{
    PluginDirectory directory;
    ASSERT_TRUE(directory.ReplaceVerified(MakeCommand("instance-a", "127.0.0.1:9200")).IsSuccess());
    ASSERT_TRUE(
        directory.Remove({"127.0.0.1:9200", "instance-a"}, worker::PluginRemovalReason::kWorkerStopping).has_value());

    // 旧实例移除后端口即释放，异 Key 插件可复用同端口注册，endpoint 归属不得残留
    const auto result = directory.ReplaceVerified(MakeCommand("instance-b", "127.0.0.1:9200", "acoustic", 99));
    EXPECT_EQ(RegisterStatus::kRegistered, result.status);
    EXPECT_FALSE(result.replaced.has_value());
}

TEST(PluginDirectoryTest, ExpiredEndpointCanBeReusedByDifferentPluginKey)
{
    auto now = worker::TimePoint{};
    PluginDirectoryOptions options;
    options.heartbeatTimeout = std::chrono::milliseconds(10);
    options.clockNow = [&now]() { return now; };
    PluginDirectory directory(options);
    ASSERT_TRUE(directory.ReplaceVerified(MakeCommand("instance-a", "127.0.0.1:9200")).IsSuccess());

    now += std::chrono::milliseconds(11);
    ASSERT_EQ(1U, directory.Expire().size());

    // 心跳超时被清扫后，端口随实例消亡即释放
    const auto result = directory.ReplaceVerified(MakeCommand("instance-b", "127.0.0.1:9200", "acoustic", 99));
    EXPECT_EQ(RegisterStatus::kRegistered, result.status);
}

TEST(PluginDirectoryTest, UnsweptExpiredInstanceDoesNotBlockEndpointReuse)
{
    auto now = worker::TimePoint{};
    PluginDirectoryOptions options;
    options.heartbeatTimeout = std::chrono::milliseconds(10);
    options.clockNow = [&now]() { return now; };
    PluginDirectory directory(options);
    ASSERT_TRUE(directory.ReplaceVerified(MakeCommand("instance-a", "127.0.0.1:9200")).IsSuccess());

    // 心跳已过期但尚未被后台清扫：死实例不占用端口，异 Key 可直接注册
    now += std::chrono::milliseconds(11);
    const auto result = directory.ReplaceVerified(MakeCommand("instance-b", "127.0.0.1:9200", "acoustic", 99));
    EXPECT_EQ(RegisterStatus::kRegistered, result.status);

    // 随后的清扫只移除死实例，不触碰同端口新注册的活实例（死活共存安全）
    ASSERT_EQ(1U, directory.Expire().size());
    EXPECT_TRUE(directory.Find("instance-b").has_value());
    EXPECT_EQ(1U, directory.Count());
}

}  // namespace
}  // namespace dcp
