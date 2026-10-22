#include "support/PluginRegistrationTestSupport.h"
/**
 * @file PluginDirectoryTest.cpp
 * @brief Plugin 实例 目录测试
 */

#include <algorithm>
#include <atomic>
#include <chrono>
#include <stdexcept>
#include <string>
#include <thread>
#include <type_traits>
#include <utility>

#include <gtest/gtest.h>

#include "execution/PluginDirectory.h"
#include "support/ExecutionFixture.h"

namespace dcp {
namespace {

PluginSelection Route(std::string_view value)
{
    auto suffix = std::string(value.substr(value.find('/') + 1));
    std::replace(suffix.begin(), suffix.end(), '/', '.');
    return test::TestSelection("test.model." + suffix);
}

PluginInstanceAdvertisement MakeCommand(
    const std::string& instanceId, const std::string& endpoint, const std::string& subtype = "acoustic",
    std::int64_t id = 12
)
{
    PluginInstanceAdvertisement command;
    command.advertisement = test::TestDescriptor(
        "test.model." + (subtype.empty() ? std::string("default") : subtype) + "." + std::to_string(id)
    );
    command.advertisement.displayName = "Bellhop 声场模型";
    command.instanceName = "测试实例";
    command.instanceId = instanceId;
    command.rpcEndpoint = endpoint;
    return command;
}

std::size_t ActiveInvocations(PluginDirectory& directory, const std::string& instanceId)
{
    const auto instance = directory.Find(instanceId);
    if (!instance) {
        ADD_FAILURE() << "未找到测试实例：" << instanceId;
        return 0;
    }
    return instance->activeInvocations;
}

TEST(PluginDirectoryTest, RegistrationFreezesProcessIdentityWithinBusinessInstance)
{
    PluginDirectory directory;
    auto command = test::EnabledRegistration(MakeCommand("instance", "127.0.0.1:9200"));
    command.processId = 123;
    command.processStartTicks = 456;
    ASSERT_TRUE(directory.RegisterPlugin(command).IsSuccess());
    auto current = directory.Find(command.instanceId);
    if (!current) {
        FAIL() << "缺少预期的实例、替换身份或预算预留";
        return;
    }
    EXPECT_EQ(current->processId, 123U);
    EXPECT_EQ(current->processStartTicks, 456U);
    EXPECT_TRUE(directory.RegisterPlugin(command).IsSuccess());
    ++command.processStartTicks;
    EXPECT_EQ(directory.RegisterPlugin(command).status, RegisterStatus::kConflict);
    command.processStartTicks = 456;
    ++command.processId;
    EXPECT_EQ(directory.RegisterPlugin(command).status, RegisterStatus::kConflict);
}

TEST(PluginDirectoryTest, DirectoryBudgetAndSharedSnapshotPreserveOldReservationOwnership)
{
    auto budget = std::make_shared<memory::MemoryBudget>(256 * 1024);
    PluginDirectoryOptions options;
    options.memoryBudget = budget;
    auto directory = std::make_unique<PluginDirectory>(options);
    auto command = test::EnabledRegistration(MakeCommand("old", "127.0.0.1:9200"));
    ASSERT_TRUE(directory->RegisterPlugin(command).IsSuccess());
    const auto oldBytes = budget->Snapshot().usedBytes;
    ASSERT_GT(oldBytes, 0U);
    auto reserved = directory->Reserve(Route("model/acoustic/12"), 1);
    ASSERT_TRUE(reserved);
    command.instanceId = "new";
    ASSERT_TRUE(directory->RegisterPlugin(command).IsSuccess());
    const auto withOldTail = budget->Snapshot().usedBytes;
    EXPECT_GT(withOldTail, oldBytes);
    reserved.reset();
    EXPECT_EQ(budget->Snapshot().usedBytes, withOldTail - oldBytes);
    auto snapshot = directory->CaptureAdvertisements();
    ASSERT_EQ(snapshot->size(), 1U);
    EXPECT_EQ(snapshot->front().instanceId, "new");
    directory.reset();
    EXPECT_GT(budget->Snapshot().usedBytes, 0U);
    snapshot.reset();
    EXPECT_EQ(budget->Snapshot().usedBytes, 0U);
}

TEST(PluginDirectoryTest, RegistrationAndSnapshotBudgetFailureKeepExistingFrozenIdentity)
{
    auto budget = std::make_shared<memory::MemoryBudget>(64 * 1024);
    PluginDirectoryOptions options;
    options.memoryBudget = budget;
    PluginDirectory directory(options);
    auto command = test::EnabledRegistration(MakeCommand("current", "127.0.0.1:9200"));
    ASSERT_TRUE(directory.RegisterPlugin(command).IsSuccess());
    const auto resident = budget->Snapshot().usedBytes;
    auto blocker = budget->TryAcquire(budget->Limit() - resident);
    ASSERT_TRUE(blocker);
    command.instanceId = "replacement";
    EXPECT_FALSE(directory.RegisterPlugin(command).IsSuccess());
    EXPECT_TRUE(directory.Contains({command.rpcEndpoint, "current"}));
    EXPECT_THROW(directory.CaptureAdvertisements(), std::runtime_error);
    blocker.reset();
    EXPECT_TRUE(directory.RegisterPlugin(command).IsSuccess());
    EXPECT_FALSE(directory.Contains({command.rpcEndpoint, "current"}));
    EXPECT_TRUE(directory.Contains({command.rpcEndpoint, "replacement"}));
}

TEST(PluginDirectoryTest, RegistrationAndRemovalReturnIdentityWithoutRetainingFullAdvertisements)
{
    auto budget = std::make_shared<memory::MemoryBudget>(256 * 1024);
    PluginDirectoryOptions options;
    options.memoryBudget = budget;
    auto directory = std::make_unique<PluginDirectory>(options);
    auto command = test::EnabledRegistration(MakeCommand("old", "127.0.0.1:9200"));
    auto original = directory->RegisterPlugin(command);
    ASSERT_TRUE(original.IsSuccess());
    command.instanceId = "new";
    auto replacement = directory->RegisterPlugin(command);
    ASSERT_TRUE(replacement.IsChanged());
    if (!replacement.replaced) {
        FAIL() << "缺少预期的实例、替换身份或预算预留";
        return;
    }
    auto removed = directory->Clear(node_execution::PluginRemovalReason::kWorkerStopping);
    ASSERT_EQ(removed.size(), 1U);
    directory.reset();
    EXPECT_EQ(budget->Snapshot().usedBytes, 0U);
    EXPECT_EQ(original.instance.instanceId, "old");
    EXPECT_EQ(original.instance.rpcEndpoint, command.rpcEndpoint);
    EXPECT_EQ(replacement.instance.instanceId, "new");
    EXPECT_EQ(replacement.replaced->instance.instanceId, "old");
    EXPECT_EQ(removed.front().instance.instanceId, "new");
}

TEST(PluginDirectoryTest, EmptyOnlineSnapshotDoesNotReserveTheFrozenCatalogAgain)
{
    auto budget = std::make_shared<memory::MemoryBudget>(64 * 1024);
    PluginDirectoryOptions options;
    options.memoryBudget = budget;
    PluginDirectory directory(options);
    auto command = test::EnabledRegistration(MakeCommand("current", "127.0.0.1:9200"));
    ASSERT_TRUE(directory.RegisterPlugin(command).IsSuccess());
    ASSERT_TRUE(directory.Remove(
        {command.rpcEndpoint, command.instanceId}, node_execution::PluginRemovalReason::kWorkerStopping
    ));
    ASSERT_EQ(directory.Count(), 0U);
    const auto frozen = budget->Snapshot().usedBytes;
    auto otherWork = budget->TryAcquire(budget->Limit() - frozen - 1024);
    if (!otherWork) {
        FAIL() << "缺少预期的实例、替换身份或预算预留";
        return;
    }
    auto snapshot = directory.CaptureAdvertisements();
    EXPECT_TRUE(snapshot->empty());
    EXPECT_LT(budget->Snapshot().usedBytes - frozen - otherWork->Size(), 1024U);
}

TEST(PluginDirectoryTest, ActivityLimitChecksExactLiveIdentityWithoutCreatingAdvertisementCopies)
{
    node_execution::TimePoint now{};
    PluginDirectoryOptions options;
    options.clockNow = [&now] { return now; };
    PluginDirectory directory(options);
    auto command = test::EnabledRegistration(MakeCommand("old", "127.0.0.1:9200"));
    ASSERT_TRUE(directory.RegisterPlugin(command).IsSuccess());
    const node_execution::RuntimeToken original{command.rpcEndpoint, command.instanceId};
    EXPECT_EQ(directory.ActivityLimit(original), command.advertisement.maxActiveExecutions);
    EXPECT_FALSE(directory.ActivityLimit({"127.0.0.1:9201", command.instanceId}));
    command.instanceId = "new";
    ASSERT_TRUE(directory.RegisterPlugin(command).IsSuccess());
    EXPECT_FALSE(directory.ActivityLimit(original));
    const node_execution::RuntimeToken current{command.rpcEndpoint, command.instanceId};
    EXPECT_EQ(directory.ActivityLimit(current), command.advertisement.maxActiveExecutions);
    now += options.heartbeatTimeout;
    EXPECT_FALSE(directory.ActivityLimit(current));
}

TEST(PluginDirectoryTest, ReservationMovesReleaseOnceAndFenceReplacement)
{
    static_assert(!std::is_copy_constructible_v<PluginReservation>);
    static_assert(std::is_nothrow_move_constructible_v<PluginReservation>);
    static_assert(std::is_nothrow_move_assignable_v<PluginReservation>);
    PluginDirectory directory;
    auto command = MakeCommand("old", "127.0.0.1:9200");
    command.advertisement.publishedLimits.maxActiveExecutions = 1;
    command.advertisement.publishedLimits.maxQueuedTasks = 0;
    ASSERT_TRUE(directory.RegisterPlugin(test::EnabledRegistration(command)).IsSuccess());
    {
        auto first = directory.Reserve(Route("model/acoustic/12"), 1);
        if (!first) {
            FAIL() << "预留失败";
            return;
        }
        auto moved = std::move(*first);
        first.reset();
        EXPECT_FALSE(directory.Reserve(Route("model/acoustic/12"), 1));
        EXPECT_EQ(ActiveInvocations(directory, "old"), 1U);
    }
    auto old = directory.Reserve(Route("model/acoustic/12"), 1);
    ASSERT_TRUE(old);
    command.instanceId = "new";
    ASSERT_TRUE(directory.RegisterPlugin(test::EnabledRegistration(command)).IsSuccess());
    auto current = directory.Reserve(Route("model/acoustic/12"), 1);
    ASSERT_TRUE(current);
    old.reset();
    EXPECT_FALSE(directory.Reserve(Route("model/acoustic/12"), 1));
    current.reset();
    EXPECT_TRUE(directory.Reserve(Route("model/acoustic/12"), 1));
}

TEST(PluginDirectoryTest, MoveAssignmentReleasesPreviousReservationAndUnwindingRestoresCapacity)
{
    PluginDirectory directory;
    auto command = MakeCommand("first", "127.0.0.1:9200");
    command.advertisement.publishedLimits.maxActiveExecutions = 1;
    command.advertisement.publishedLimits.maxQueuedTasks = 0;
    ASSERT_TRUE(directory.RegisterPlugin(test::EnabledRegistration(command)).IsSuccess());
    command.instanceId = "second";
    command.rpcEndpoint = "127.0.0.1:9201";
    ASSERT_TRUE(directory.RegisterPlugin(test::EnabledRegistration(command)).IsSuccess());
    {
        auto first = directory.Reserve(Route("model/acoustic/12"), 1);
        auto second = directory.Reserve(Route("model/acoustic/12"), 1);
        if (!first || !second) {
            FAIL() << "双实例预留失败";
            return;
        }
        const auto previousId = first->Target().instanceId;
        *first = std::move(*second);
        second.reset();
        EXPECT_EQ(ActiveInvocations(directory, previousId), 0U);
        EXPECT_EQ(ActiveInvocations(directory, first->Target().instanceId), 1U);
    }
    bool caught = false;
    try {
        auto reserved = directory.Reserve(Route("model/acoustic/12"), 1);
        ASSERT_TRUE(reserved);
        throw std::runtime_error("模拟发起异常");
    } catch (const std::runtime_error& error) {
        caught = true;
        EXPECT_STREQ(error.what(), "模拟发起异常");
    }
    EXPECT_TRUE(caught);
    EXPECT_EQ(ActiveInvocations(directory, "first"), 0U);
    EXPECT_EQ(ActiveInvocations(directory, "second"), 0U);
}

TEST(PluginDirectoryTest, VerifiedRuntimeCanBeSelectedAndTouched)
{
    PluginDirectory directory;
    ASSERT_TRUE(
        directory.RegisterPlugin(test::EnabledRegistration(MakeCommand("instance-a", "127.0.0.1:9200"))).IsSuccess()
    );

    const auto target = directory.Reserve(Route("model/acoustic/12"), 1);
    if (!target) {
        FAIL() << "已登记实例没有可执行目标";
        return;
    }
    EXPECT_EQ("instance-a", target->Target().instanceId);
    EXPECT_TRUE(directory.Touch({"127.0.0.1:9200", "instance-a"}));
}

TEST(PluginDirectoryTest, ReusedEndpointReplacesOnlySamePluginId)
{
    PluginDirectory directory;
    ASSERT_TRUE(
        directory.RegisterPlugin(test::EnabledRegistration(MakeCommand("instance-old", "127.0.0.1:9200"))).IsSuccess()
    );
    const auto replacement =
        directory.RegisterPlugin(test::EnabledRegistration(MakeCommand("instance-new", "127.0.0.1:9200")));
    ASSERT_TRUE(replacement.IsSuccess());
    if (!replacement.replaced) {
        FAIL() << "替换注册丢失旧实例信息";
        return;
    }
    EXPECT_EQ("instance-old", replacement.replaced->instance.instanceId);

    const auto conflict =
        directory.RegisterPlugin(test::EnabledRegistration(MakeCommand("other", "127.0.0.1:9200", "other")));
    EXPECT_EQ(RegisterStatus::kConflict, conflict.status);
}

TEST(PluginDirectoryTest, DistinctPluginIdsCannotStealEndpoint)
{
    PluginDirectory directory;
    ASSERT_TRUE(directory.RegisterPlugin(test::EnabledRegistration(MakeCommand("instance-old", "127.0.0.1:9200", "")))
                    .IsSuccess());

    const auto conflict =
        directory.RegisterPlugin(test::EnabledRegistration(MakeCommand("instance-new", "127.0.0.1:9200", "acoustic")));
    EXPECT_EQ(RegisterStatus::kConflict, conflict.status);
    EXPECT_TRUE(directory.Find("instance-old").has_value());
    EXPECT_FALSE(directory.Find("instance-new").has_value());
}

TEST(PluginDirectoryTest, SameInstanceIdCannotChangePluginId)
{
    PluginDirectory directory;
    ASSERT_TRUE(
        directory.RegisterPlugin(test::EnabledRegistration(MakeCommand("instance-a", "127.0.0.1:9200", ""))).IsSuccess()
    );

    const auto conflict =
        directory.RegisterPlugin(test::EnabledRegistration(MakeCommand("instance-a", "127.0.0.1:9200", "acoustic")));
    EXPECT_EQ(RegisterStatus::kConflict, conflict.status);

    const auto instance = directory.Find("instance-a");
    if (!instance) {
        FAIL() << "冲突注册错误地删除了原实例";
        return;
    }
    EXPECT_EQ(instance->advertisement.contract.release.pluginId, "test.model.default.12");
}

TEST(PluginDirectoryTest, StaleTokenCannotTouchOrRemoveReplacement)
{
    PluginDirectory directory;
    ASSERT_TRUE(
        directory.RegisterPlugin(test::EnabledRegistration(MakeCommand("instance-old", "127.0.0.1:9200"))).IsSuccess()
    );
    ASSERT_TRUE(
        directory.RegisterPlugin(test::EnabledRegistration(MakeCommand("instance-new", "127.0.0.1:9200"))).IsSuccess()
    );

    const node_execution::RuntimeToken stale{"127.0.0.1:9200", "instance-old"};
    EXPECT_FALSE(directory.Touch(stale));
    EXPECT_FALSE(directory.Remove(stale, node_execution::PluginRemovalReason::kHeartbeatTimeout).has_value());
    EXPECT_TRUE(directory.Find("instance-new").has_value());
}

TEST(PluginDirectoryTest, IncompleteIdentityIsRejected)
{
    PluginDirectory directory;
    auto command = MakeCommand("instance-a", "127.0.0.1:9200");
    const auto pluginId = command.advertisement.contract.release.pluginId;
    command.advertisement.contract.release.pluginId.clear();
    EXPECT_EQ(RegisterStatus::kInvalid, directory.RegisterPlugin(test::EnabledRegistration(command)).status);
    EXPECT_FALSE(directory.Find("instance-a").has_value());

    command.advertisement.contract.release.pluginId = pluginId;
    command.advertisement.displayName.clear();
    ASSERT_TRUE(directory.RegisterPlugin(test::EnabledRegistration(command)).IsSuccess());
    const auto registered = directory.Find("instance-a");
    ASSERT_TRUE(registered);
    if (!registered) {
        return;
    }
    EXPECT_TRUE(registered->advertisement.displayName.empty());
}

TEST(PluginDirectoryTest, HeartbeatTimeoutRemovesRuntime)
{
    auto now = node_execution::TimePoint{};
    PluginDirectoryOptions options;
    options.heartbeatTimeout = std::chrono::milliseconds(10);
    options.clockNow = [&now]() { return now; };
    PluginDirectory directory(options);
    ASSERT_TRUE(
        directory.RegisterPlugin(test::EnabledRegistration(MakeCommand("instance-a", "127.0.0.1:9200"))).IsSuccess()
    );

    now += std::chrono::milliseconds(11);
    const auto removed = directory.Expire();
    ASSERT_EQ(1U, removed.size());
    EXPECT_EQ(node_execution::PluginRemovalReason::kHeartbeatTimeout, removed.front().reason);
    EXPECT_EQ(0U, directory.Count());
}

TEST(PluginDirectoryTest, RoundRobinSelectsLiveInstances)
{
    PluginDirectory directory;
    ASSERT_TRUE(
        directory.RegisterPlugin(test::EnabledRegistration(MakeCommand("instance-a", "127.0.0.1:9200"))).IsSuccess()
    );
    ASSERT_TRUE(
        directory.RegisterPlugin(test::EnabledRegistration(MakeCommand("instance-b", "127.0.0.1:9201"))).IsSuccess()
    );

    const auto first = directory.Reserve(Route("model/acoustic/12"), 1);
    const auto second = directory.Reserve(Route("model/acoustic/12"), 1);
    if (!first || !second) {
        FAIL() << "在线轮转目录返回空目标";
        return;
    }
    EXPECT_NE(first->Target().instanceId, second->Target().instanceId);
}

TEST(PluginDirectoryTest, RouteBucketsRemainIsolatedAcrossRemoveAndClear)
{
    PluginDirectory directory;
    ASSERT_TRUE(
        directory.RegisterPlugin(test::EnabledRegistration(MakeCommand("instance-a", "127.0.0.1:9200"))).IsSuccess()
    );
    ASSERT_TRUE(
        directory.RegisterPlugin(test::EnabledRegistration(MakeCommand("instance-b", "127.0.0.1:9201"))).IsSuccess()
    );
    ASSERT_TRUE(
        directory.RegisterPlugin(test::EnabledRegistration(MakeCommand("instance-c", "127.0.0.1:9202", "acoustic", 99)))
            .IsSuccess()
    );

    const auto first = directory.Reserve(Route("model/acoustic/12"), 1);
    const auto second = directory.Reserve(Route("model/acoustic/12"), 1);
    const auto isolated = directory.Reserve(Route("model/acoustic/99"), 1);
    if (!first || !second || !isolated) {
        FAIL() << "发布隔离目录丢失在线目标";
        return;
    }
    EXPECT_EQ("instance-a", first->Target().instanceId);
    EXPECT_EQ("instance-b", second->Target().instanceId);
    EXPECT_EQ("instance-c", isolated->Target().instanceId);

    ASSERT_TRUE(directory.Remove({"127.0.0.1:9201", "instance-b"}, node_execution::PluginRemovalReason::kWorkerStopping)
                    .has_value());
    const auto remaining = directory.Reserve(Route("model/acoustic/12"), 1);
    if (!remaining) {
        FAIL() << "删除其他实例后丢失仍在线目标";
        return;
    }
    EXPECT_EQ("instance-a", remaining->Target().instanceId);
    EXPECT_EQ(2U, directory.Clear(node_execution::PluginRemovalReason::kWorkerStopping).size());
    EXPECT_FALSE(directory.Reserve(Route("model/acoustic/12"), 1).has_value());
    EXPECT_FALSE(directory.Reserve(Route("model/acoustic/99"), 1).has_value());
}

TEST(PluginDirectoryTest, UnsweptExpiredMemberIsIgnoredDuringRoundRobin)
{
    auto now = node_execution::TimePoint{};
    PluginDirectoryOptions options;
    options.heartbeatTimeout = std::chrono::milliseconds(10);
    options.clockNow = [&now]() { return now; };
    PluginDirectory directory(options);
    ASSERT_TRUE(
        directory.RegisterPlugin(test::EnabledRegistration(MakeCommand("instance-a", "127.0.0.1:9200"))).IsSuccess()
    );
    now += std::chrono::milliseconds(5);
    ASSERT_TRUE(
        directory.RegisterPlugin(test::EnabledRegistration(MakeCommand("instance-b", "127.0.0.1:9201"))).IsSuccess()
    );

    now += std::chrono::milliseconds(6);
    const auto first = directory.Reserve(Route("model/acoustic/12"), 1);
    const auto second = directory.Reserve(Route("model/acoustic/12"), 1);
    if (!first || !second) {
        FAIL() << "忽略过期实例时丢失有效目标";
        return;
    }
    EXPECT_EQ("instance-b", first->Target().instanceId);
    EXPECT_EQ("instance-b", second->Target().instanceId);
    ASSERT_EQ(1U, directory.Expire().size());
    const auto afterSweep = directory.Reserve(Route("model/acoustic/12"), 1);
    if (!afterSweep) {
        FAIL() << "过期清理丢失有效实例";
        return;
    }
    EXPECT_EQ("instance-b", afterSweep->Target().instanceId);
}

TEST(PluginDirectoryTest, SelectionAndEndpointReplacementRemainAtomic)
{
    PluginDirectory directory;
    const std::string endpoint = "127.0.0.1:9200";
    ASSERT_TRUE(directory.RegisterPlugin(test::EnabledRegistration(MakeCommand("instance-0", endpoint))).IsSuccess());
    std::atomic<bool> finished{false};
    std::atomic<bool> observedInvalidTarget{false};
    std::thread selector([&]() {
        while (!finished.load(std::memory_order_acquire)) {
            const auto target = directory.Reserve(Route("model/acoustic/12"), 1);
            if (!target.has_value() || target->Target().rpcEndpoint != endpoint ||
                target->Target().instanceId.empty()) {
                observedInvalidTarget.store(true, std::memory_order_release);
                return;
            }
        }
    });

    bool replacementsSucceeded = true;
    for (int instanceNumber = 1; instanceNumber <= 200; ++instanceNumber) {
        if (!directory
                 .RegisterPlugin(
                     test::EnabledRegistration(MakeCommand("instance-" + std::to_string(instanceNumber), endpoint))
                 )
                 .IsSuccess()) {
            replacementsSucceeded = false;
            break;
        }
    }
    finished.store(true, std::memory_order_release);
    selector.join();

    EXPECT_TRUE(replacementsSucceeded);
    EXPECT_FALSE(observedInvalidTarget.load(std::memory_order_acquire));
    const auto finalTarget = directory.Reserve(Route("model/acoustic/12"), 1);
    if (!finalTarget) {
        FAIL() << "原子替换完成后未找到最终目标";
        return;
    }
    EXPECT_EQ("instance-200", finalTarget->Target().instanceId);
}

TEST(PluginDirectoryTest, IdempotentDuplicateKeepsIdentityAndRefreshesHeartbeat)
{
    PluginDirectory directory;
    ASSERT_TRUE(
        directory.RegisterPlugin(test::EnabledRegistration(MakeCommand("instance-a", "127.0.0.1:9200"))).IsSuccess()
    );
    const auto before = directory.Find("instance-a");
    if (!before) {
        FAIL() << "重复注册前未找到实例";
        return;
    }

    const auto result =
        directory.RegisterPlugin(test::EnabledRegistration(MakeCommand("instance-a", "127.0.0.1:9200")));
    EXPECT_EQ(RegisterStatus::kIdempotent, result.status);
    const auto after = directory.Find("instance-a");
    if (!after) {
        FAIL() << "重复注册后未找到实例";
        return;
    }
    EXPECT_EQ(before->advertisement.contract.release.pluginId, after->advertisement.contract.release.pluginId);
    EXPECT_EQ(before->advertisement, after->advertisement);
    EXPECT_EQ(before->instanceId, after->instanceId);
    EXPECT_GT(after->heartbeatDeadline, before->heartbeatDeadline);
}

TEST(PluginDirectoryTest, SameReleaseDifferentDigestIsRejectedWithoutMutation)
{
    PluginDirectory directory;
    ASSERT_TRUE(
        directory.RegisterPlugin(test::EnabledRegistration(MakeCommand("instance-a", "127.0.0.1:9200"))).IsSuccess()
    );

    auto conflicting = MakeCommand("instance-b", "127.0.0.1:9201");
    conflicting.advertisement.contract.release.version += "+other";
    EXPECT_EQ(RegisterStatus::kConflict, directory.RegisterPlugin(test::EnabledRegistration(conflicting)).status);

    const auto instance = directory.Find("instance-a");
    if (!instance) {
        FAIL() << "摘要冲突错误地删除了原实例";
        return;
    }
    EXPECT_EQ("Bellhop 声场模型", instance->advertisement.displayName);
    EXPECT_FALSE(directory.Find("instance-b").has_value());
}

TEST(PluginDirectoryTest, TimeoutSweepRemovesOnlyExpiredSession)
{
    auto now = node_execution::TimePoint{};
    PluginDirectoryOptions options;
    options.heartbeatTimeout = std::chrono::milliseconds(10);
    options.clockNow = [&now]() { return now; };
    PluginDirectory directory(options);
    ASSERT_TRUE(
        directory.RegisterPlugin(test::EnabledRegistration(MakeCommand("instance-a", "127.0.0.1:9200"))).IsSuccess()
    );
    now += std::chrono::milliseconds(5);
    ASSERT_TRUE(
        directory.RegisterPlugin(test::EnabledRegistration(MakeCommand("instance-b", "127.0.0.1:9201"))).IsSuccess()
    );

    now += std::chrono::milliseconds(6);
    const auto removed = directory.Expire();
    ASSERT_EQ(1U, removed.size());
    EXPECT_EQ("instance-a", removed.front().instance.instanceId);
    EXPECT_EQ(node_execution::PluginRemovalReason::kHeartbeatTimeout, removed.front().reason);
    EXPECT_TRUE(directory.Find("instance-b").has_value());
}

TEST(PluginDirectoryTest, RemovedEndpointCanBeReusedByDifferentPluginId)
{
    PluginDirectory directory;
    ASSERT_TRUE(
        directory.RegisterPlugin(test::EnabledRegistration(MakeCommand("instance-a", "127.0.0.1:9200"))).IsSuccess()
    );
    ASSERT_TRUE(directory.Remove({"127.0.0.1:9200", "instance-a"}, node_execution::PluginRemovalReason::kWorkerStopping)
                    .has_value());

    // 旧实例移除后端口即释放，异 Key 插件可复用同端口注册，endpoint 归属不得残留
    const auto result =
        directory.RegisterPlugin(test::EnabledRegistration(MakeCommand("instance-b", "127.0.0.1:9200", "acoustic", 99))
        );
    EXPECT_EQ(RegisterStatus::kRegistered, result.status);
    EXPECT_FALSE(result.replaced.has_value());
}

TEST(PluginDirectoryTest, ExpiredEndpointCanBeReusedByDifferentPluginId)
{
    auto now = node_execution::TimePoint{};
    PluginDirectoryOptions options;
    options.heartbeatTimeout = std::chrono::milliseconds(10);
    options.clockNow = [&now]() { return now; };
    PluginDirectory directory(options);
    ASSERT_TRUE(
        directory.RegisterPlugin(test::EnabledRegistration(MakeCommand("instance-a", "127.0.0.1:9200"))).IsSuccess()
    );

    now += std::chrono::milliseconds(11);
    ASSERT_EQ(1U, directory.Expire().size());

    // 心跳超时被清扫后，端口随实例消亡即释放
    const auto result =
        directory.RegisterPlugin(test::EnabledRegistration(MakeCommand("instance-b", "127.0.0.1:9200", "acoustic", 99))
        );
    EXPECT_EQ(RegisterStatus::kRegistered, result.status);
}

TEST(PluginDirectoryTest, UnsweptExpiredInstanceDoesNotBlockEndpointReuse)
{
    auto now = node_execution::TimePoint{};
    PluginDirectoryOptions options;
    options.heartbeatTimeout = std::chrono::milliseconds(10);
    options.clockNow = [&now]() { return now; };
    PluginDirectory directory(options);
    ASSERT_TRUE(
        directory.RegisterPlugin(test::EnabledRegistration(MakeCommand("instance-a", "127.0.0.1:9200"))).IsSuccess()
    );

    // 心跳已过期但尚未被后台清扫：死实例不占用端口，异 Key 可直接注册
    now += std::chrono::milliseconds(11);
    const auto result =
        directory.RegisterPlugin(test::EnabledRegistration(MakeCommand("instance-b", "127.0.0.1:9200", "acoustic", 99))
        );
    EXPECT_EQ(RegisterStatus::kRegistered, result.status);

    // 接管时立即退役旧 UUID，后续清扫不再重复通知，旧登记也不能反向接管。
    EXPECT_TRUE(result.replaced);
    EXPECT_TRUE(directory.Expire().empty());
    EXPECT_EQ(
        directory.RegisterPlugin(test::EnabledRegistration(MakeCommand("instance-a", "127.0.0.1:9200"))).status,
        RegisterStatus::kConflict
    );
    EXPECT_TRUE(directory.Find("instance-b").has_value());
    EXPECT_EQ(1U, directory.Count());
}

}  // namespace
TEST(PluginDirectoryTest, AdvertisesAndSelectsOnlyInputsAcceptedByWorkerTransport)
{
    PluginDirectoryOptions options;
    options.maxInputSize = 16 * 1024 * 1024;
    PluginDirectory directory(options);
    auto command = MakeCommand("instance-a", "127.0.0.1:9200");
    command.advertisement.publishedLimits.maxInputBytes = 64 * 1024 * 1024;
    ASSERT_TRUE(directory.RegisterPlugin(test::EnabledRegistration(command)).IsSuccess());
    const auto projection = directory.Capture();
    ASSERT_EQ(projection.plugins.size(), 1U);
    EXPECT_EQ(projection.plugins.front().advertisement.publishedLimits.maxInputBytes, 64U * 1024 * 1024);
    EXPECT_EQ(projection.plugins.front().advertisement.enabledOperations.front().maxInputBytes, options.maxInputSize);
    EXPECT_TRUE(directory.Reserve(Route("model/acoustic/12"), options.maxInputSize));
    EXPECT_FALSE(directory.Reserve(Route("model/acoustic/12"), options.maxInputSize + 1));
    EXPECT_EQ(directory.RegisterPlugin(test::EnabledRegistration(command)).status, RegisterStatus::kIdempotent);
}

TEST(PluginDirectoryTest, InputClampCannotHideInvalidCapabilityDeclaration)
{
    dcp::PluginDirectoryOptions options;
    options.maxInputSize = 8;
    dcp::PluginDirectory directory(options);
    auto command = dcp::test::EnabledRegistration(MakeCommand("instance-invalid", "127.0.0.1:9200"));
    command.advertisement.publishedLimits.maxInputBytes = 16;
    command.advertisement.enabledOperations.front().maxInputBytes = 32;
    EXPECT_EQ(directory.RegisterPlugin(std::move(command)).status, dcp::RegisterStatus::kInvalid);
    EXPECT_EQ(directory.Count(), 0U);
}

}  // namespace dcp
