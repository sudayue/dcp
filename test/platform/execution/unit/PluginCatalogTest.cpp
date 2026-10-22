/** @file PluginCatalogTest.cpp
 * @brief 纯核心对精确发布、实例租约和异构容量的行为验证。
 */
#include <algorithm>
#include <chrono>
#include <string>
#include <utility>

#include <gtest/gtest.h>

#include "execution/PluginCatalog.h"
#include "support/PluginRegistrationTestSupport.h"

namespace dcp {
namespace {
PluginInstanceAdvertisement Command(const std::string& instanceId, const std::string& endpoint)
{
    PluginInstanceAdvertisement command;
    command.instanceId = instanceId;
    command.rpcEndpoint = endpoint;
    command.instanceName = "节点测试";
    auto& descriptor = command.advertisement;
    descriptor.publishedLimits = test::kTestPublishedLimits;
    descriptor.contract.release.pluginId = "test.echo";
    descriptor.displayName = "测试能力";
    descriptor.contract.release.version = "1.0";
    descriptor.contract.operations = {{"echo.copy", PayloadEncoding::kJson, PayloadEncoding::kJson}};
    descriptor.publishedLimits.maxInputBytes = 1024;
    descriptor.publishedLimits.maxResultBytes = 4096;
    return command;
}

PluginSelection Selection(const PluginInstanceAdvertisement& command)
{
    const auto& descriptor = command.advertisement;
    return {{descriptor.contract.release.pluginId, descriptor.contract.release.version}, "echo.copy"};
}

TEST(PluginReleaseCatalog, DifferentInstanceCapacityAndDisplayNamesDoNotConflictWithRelease)
{
    PluginCatalog catalog;
    const node_execution::TimePoint now{};
    auto first = Command("first", "127.0.0.1:1");
    auto second = Command("second", "127.0.0.1:2");
    second.advertisement.publishedLimits.maxActiveExecutions = 2;
    second.advertisement.publishedLimits.maxInputBytes = 16;
    second.advertisement.displayName = "可变展示名";
    ASSERT_TRUE(catalog.RegisterPlugin(test::EnabledRegistration(first), now).IsSuccess());
    ASSERT_TRUE(catalog.RegisterPlugin(test::EnabledRegistration(second), now).IsSuccess());
    EXPECT_EQ(catalog.Count(now), 2U);
    const auto selected = catalog.Reserve(Selection(first), 1024, now);
    ASSERT_TRUE(selected);
    if (selected) {
        EXPECT_EQ(selected->instanceId, "first");
    }
}

TEST(PluginReleaseCatalog, EquivalentVersionTextConflictPreservesOriginalCapacity)
{
    PluginCatalog catalog;
    const node_execution::TimePoint now{};
    const auto first = Command("first", "127.0.0.1:1");
    auto second = Command("second", "127.0.0.1:2");
    ASSERT_TRUE(catalog.RegisterPlugin(test::EnabledRegistration(first), now).IsSuccess());
    for (const auto* version : {"1.0.0", "v1.0", "1.0+build"}) {
        second.advertisement.contract.release.version = version;
        EXPECT_EQ(catalog.RegisterPlugin(test::EnabledRegistration(second), now).status, RegisterStatus::kConflict);
        EXPECT_EQ(catalog.Count(now), 1U);
    }
    const auto reserved = catalog.Reserve(Selection(first), 1, now);
    ASSERT_TRUE(reserved);
    if (reserved) {
        catalog.Release(*reserved);
    }
    second.advertisement.contract.release.version = first.advertisement.contract.release.version;
    EXPECT_TRUE(catalog.RegisterPlugin(test::EnabledRegistration(second), now).IsSuccess());
    EXPECT_EQ(catalog.Count(now), 2U);
}

TEST(PluginReleaseCatalog, ExactVersionOperationAndInputCapacityParticipateInSelection)
{
    PluginCatalog catalog;
    const node_execution::TimePoint now{};
    const auto command = Command("first", "127.0.0.1:1");
    ASSERT_TRUE(catalog.RegisterPlugin(test::EnabledRegistration(command), now).IsSuccess());
    auto selection = Selection(command);
    const auto accepted = catalog.Reserve(selection, 1024, now);
    ASSERT_TRUE(accepted);
    if (accepted) {
        catalog.Release(*accepted);
    }
    EXPECT_FALSE(catalog.Reserve(selection, 1025, now));
    const auto fixed = catalog.Reserve(selection, 1024, now);
    if (!fixed) {
        FAIL() << "未取得预期的实例或容量预留";
        return;
    }
    EXPECT_EQ(fixed->operation.maxResultBytes, 4096U);
    catalog.Release(*fixed);
    selection.release.version = "2.0";
    EXPECT_FALSE(catalog.Reserve(selection, 1, now));
    selection = Selection(command);
    selection.release.version += "+other";
    EXPECT_FALSE(catalog.Reserve(selection, 1, now));
    selection = Selection(command);
    selection.operation = "echo.other";
    EXPECT_FALSE(catalog.Reserve(selection, 1, now));
}

TEST(PluginReleaseCatalog, EnabledSubsetsRouteWithoutChangingCompleteRelease)
{
    PluginCatalog catalog;
    const node_execution::TimePoint now{};
    auto first = Command("first", "127.0.0.1:1");
    first.advertisement.contract.operations.push_back({"echo.other", PayloadEncoding::kJson, PayloadEncoding::kJson});
    first.advertisement = test::ConfigureSingleOperation(first.advertisement, "echo.copy", 16, 32);
    auto second = first;
    second.instanceId = "second";
    second.rpcEndpoint = "127.0.0.1:2";
    second.advertisement = test::ConfigureSingleOperation(second.advertisement, "echo.other", 64, 128, 2);
    ASSERT_TRUE(catalog.RegisterPlugin(test::EnabledRegistration(first), now).IsSuccess());
    ASSERT_TRUE(catalog.RegisterPlugin(test::EnabledRegistration(second), now).IsSuccess());
    EXPECT_FALSE(catalog.Reserve(Selection(first), 17, now));
    auto target = catalog.Reserve(Selection(first), 16, now);
    ASSERT_TRUE(target);
    if (!target) {
        return;
    }
    EXPECT_EQ(target->instanceId, "first");
    EXPECT_EQ(target->operation.operation.name, "echo.copy");
    EXPECT_EQ(target->operation.maxResultBytes, 32U);
    EXPECT_FALSE(catalog.Reserve(Selection(first), 1, now));
    auto other = Selection(first);
    other.operation = "echo.other";
    auto otherTarget = catalog.Reserve(other, 64, now);
    ASSERT_TRUE(otherTarget);
    if (!otherTarget) {
        return;
    }
    EXPECT_EQ(otherTarget->instanceId, "second");
    auto changed = first;
    changed.advertisement.enabledOperations.front().maxInputBytes = 8;
    EXPECT_EQ(catalog.RegisterPlugin(test::EnabledRegistration(changed), now).status, RegisterStatus::kConflict);
}

TEST(PluginReleaseCatalog, SameSemanticVersionDifferentTextOrContractConflictsButOtherVersionCoexists)
{
    PluginCatalog catalog;
    const node_execution::TimePoint now{};
    const auto first = Command("first", "127.0.0.1:1");
    ASSERT_TRUE(catalog.RegisterPlugin(test::EnabledRegistration(first), now).IsSuccess());
    auto changed = Command("second", "127.0.0.1:2");
    changed.advertisement.contract.release.version += "+other";
    EXPECT_EQ(catalog.RegisterPlugin(test::EnabledRegistration(changed), now).status, RegisterStatus::kConflict);
    changed = Command("second", "127.0.0.1:2");
    changed.advertisement.contract.operations.front().outputEncoding = PayloadEncoding::kProtobuf;
    EXPECT_EQ(catalog.RegisterPlugin(test::EnabledRegistration(changed), now).status, RegisterStatus::kConflict);
    changed = Command("second", "127.0.0.1:2");
    changed.advertisement.contract.release.version = "2.0";
    ASSERT_TRUE(catalog.RegisterPlugin(test::EnabledRegistration(changed), now).IsSuccess());
    const auto selected = catalog.Reserve(Selection(changed), 1, now);
    ASSERT_TRUE(selected);
    if (selected) {
        EXPECT_EQ(selected->instanceId, "second");
    }
}

TEST(PluginReleaseCatalog, PinnedOldInstanceDoesNotFallBackToAnotherLiveInstance)
{
    PluginCatalog catalog;
    const node_execution::TimePoint now{};
    const auto first = Command("first", "127.0.0.1:1");
    const auto second = Command("second", "127.0.0.1:2");
    ASSERT_TRUE(catalog.RegisterPlugin(test::EnabledRegistration(first), now).IsSuccess());
    ASSERT_TRUE(catalog.RegisterPlugin(test::EnabledRegistration(second), now).IsSuccess());
    const auto selected = catalog.Reserve(Selection(first), 1, now, first.instanceId);
    ASSERT_TRUE(selected);
    if (!selected) {
        return;
    }
    EXPECT_EQ(selected->instanceId, first.instanceId);
    catalog.Release(*selected);
    ASSERT_TRUE(
        catalog.Remove({first.rpcEndpoint, first.instanceId}, node_execution::PluginRemovalReason::kRuntimeReplaced)
    );
    EXPECT_FALSE(catalog.Reserve(Selection(first), 1, now, first.instanceId));
    EXPECT_TRUE(catalog.Reserve(Selection(first), 1, now, second.instanceId));
}

TEST(PluginReleaseCatalog, SameProcessReregistrationKeepsOutstandingCapacity)
{
    PluginCatalog catalog;
    const node_execution::TimePoint now{};
    auto command = Command("first", "127.0.0.1:1");
    const auto policy = test::ConfigureSingleOperation(command.advertisement, "echo.copy", 1024, 4096);
    command.advertisement = policy;
    ASSERT_TRUE(catalog.RegisterPlugin(test::EnabledRegistration(command), now).IsSuccess());
    const auto held = catalog.Reserve(Selection(command), 1, now);
    ASSERT_TRUE(held);
    if (!held) {
        return;
    }
    const auto renewed = catalog.RegisterPlugin(test::EnabledRegistration(command), now + std::chrono::milliseconds(1));
    EXPECT_EQ(renewed.status, RegisterStatus::kIdempotent);
    const auto current = catalog.Find(command.instanceId, now + std::chrono::milliseconds(1));
    if (!current) {
        FAIL() << "未取得预期的实例或容量预留";
        return;
    }
    EXPECT_EQ(current->activeInvocations, 1U);
    EXPECT_GT(current->heartbeatDeadline, now + std::chrono::seconds(15));
    EXPECT_FALSE(catalog.Reserve(Selection(command), 1, now));
    ASSERT_TRUE(catalog.Remove(
        {command.rpcEndpoint, command.instanceId}, node_execution::PluginRemovalReason::kHeartbeatTimeout
    ));
    auto changed = command;
    changed.instanceName = "另一个展示名";
    EXPECT_EQ(catalog.RegisterPlugin(test::EnabledRegistration(changed), now).status, RegisterStatus::kConflict);
    changed = command;
    auto changedPolicy = policy;
    changedPolicy.enabledOperations.front().maxInputBytes = 512;
    changed.advertisement = std::move(changedPolicy);
    EXPECT_EQ(catalog.RegisterPlugin(test::EnabledRegistration(changed), now).status, RegisterStatus::kConflict);
    ASSERT_TRUE(catalog.RegisterPlugin(test::EnabledRegistration(command), now).IsSuccess());
    EXPECT_FALSE(catalog.Reserve(Selection(command), 1, now));
    catalog.Release(*held);
    const auto fresh = catalog.Reserve(Selection(command), 1, now);
    ASSERT_TRUE(fresh);
    if (!fresh) {
        return;
    }
    EXPECT_FALSE(catalog.Reserve(Selection(command), 1, now));
    catalog.Release(*fresh);
}

TEST(PluginReleaseCatalog, SameEndpointRestartIsProtectedFromOldHeartbeatsAndRemoval)
{
    PluginCatalog catalog;
    const node_execution::TimePoint now{};
    const auto first = Command("first", "127.0.0.1:1");
    ASSERT_TRUE(catalog.RegisterPlugin(test::EnabledRegistration(first), now).IsSuccess());
    const auto second = Command("second", first.rpcEndpoint);
    const auto replaced = catalog.RegisterPlugin(test::EnabledRegistration(second), now);
    ASSERT_TRUE(replaced.IsChanged());
    ASSERT_TRUE(replaced.replaced);
    if (replaced.replaced) {
        EXPECT_EQ(replaced.replaced->instance.instanceId, first.instanceId);
    }
    EXPECT_FALSE(catalog.Touch({first.rpcEndpoint, first.instanceId}, now));
    EXPECT_FALSE(catalog.Remove(
        {first.rpcEndpoint, first.instanceId}, node_execution::PluginRemovalReason::kCalculateTransportFailed
    ));
    EXPECT_TRUE(catalog.Find(second.instanceId, now));
}

TEST(PluginReleaseCatalog, ExpiredReregistrationRechecksOnlineReleaseConflicts)
{
    const auto first = Command("first", "127.0.0.1:1");
    auto versionConflict = Command("version-conflict", "127.0.0.1:2");
    versionConflict.advertisement.contract.release.version = "1.0.0";
    auto buildTextConflict = Command("build-text-conflict", "127.0.0.1:2");
    buildTextConflict.advertisement.contract.release.version += "+other";
    auto operationConflict = Command("operation-conflict", "127.0.0.1:2");
    operationConflict.advertisement.contract.operations.front().outputEncoding = PayloadEncoding::kProtobuf;
    const node_execution::TimePoint now{};
    const auto expired = now + std::chrono::milliseconds(20);
    for (const auto& second : {versionConflict, buildTextConflict, operationConflict}) {
        SCOPED_TRACE(second.instanceId);
        PluginCatalog catalog({std::chrono::milliseconds(20)});
        ASSERT_TRUE(catalog.RegisterPlugin(test::EnabledRegistration(first), now).IsSuccess());
        ASSERT_TRUE(catalog.RegisterPlugin(test::EnabledRegistration(second), expired).IsSuccess());
        const auto rejected = catalog.RegisterPlugin(test::EnabledRegistration(first), expired);
        EXPECT_EQ(rejected.status, RegisterStatus::kConflict);
        EXPECT_FALSE(rejected.replaced);
        EXPECT_FALSE(catalog.Contains({first.rpcEndpoint, first.instanceId}, expired));
        EXPECT_EQ(catalog.Count(expired), 1U);
        const auto selected = catalog.Reserve(Selection(second), 1, expired, second.instanceId);
        if (!selected) {
            FAIL() << "拒绝旧登记后新实例不可预留";
            return;
        }
        EXPECT_EQ(selected->instanceId, second.instanceId);
        catalog.Release(*selected);
    }
}

TEST(PluginReleaseCatalog, ExpiredReregistrationCannotReviveAlongsideNewEndpointOwner)
{
    PluginCatalog catalog({std::chrono::milliseconds(20)});
    const node_execution::TimePoint now{};
    const auto expired = now + std::chrono::milliseconds(20);
    const auto first = Command("old", "127.0.0.1:1");
    const auto second = Command("new", first.rpcEndpoint);
    ASSERT_TRUE(catalog.RegisterPlugin(test::EnabledRegistration(first), now).IsSuccess());
    ASSERT_TRUE(catalog.RegisterPlugin(test::EnabledRegistration(second), expired).IsSuccess());
    const auto rejected = catalog.RegisterPlugin(test::EnabledRegistration(first), expired);
    EXPECT_EQ(rejected.status, RegisterStatus::kConflict);
    EXPECT_FALSE(rejected.replaced);
    EXPECT_FALSE(catalog.Contains({first.rpcEndpoint, first.instanceId}, expired));
    EXPECT_TRUE(catalog.Contains({second.rpcEndpoint, second.instanceId}, expired));
    EXPECT_EQ(catalog.Count(expired), 1U);
    const auto selected = catalog.Reserve(Selection(second), 1, expired, second.instanceId);
    if (!selected) {
        FAIL() << "拒绝旧登记后端点新实例不可预留";
        return;
    }
    EXPECT_EQ(selected->instanceId, second.instanceId);
    catalog.Release(*selected);
}

TEST(PluginReleaseCatalog, ExpiredReregistrationWithoutConflictKeepsOutstandingCapacity)
{
    PluginCatalog catalog({std::chrono::milliseconds(20)});
    const node_execution::TimePoint now{};
    const auto expired = now + std::chrono::milliseconds(20);
    auto command = Command("first", "127.0.0.1:1");
    command.advertisement = test::ConfigureSingleOperation(command.advertisement, "echo.copy", 1024, 4096);
    ASSERT_TRUE(catalog.RegisterPlugin(test::EnabledRegistration(command), now).IsSuccess());
    const auto held = catalog.Reserve(Selection(command), 1, now);
    if (!held) {
        FAIL() << "初始实例预留失败";
        return;
    }
    const auto renewed = catalog.RegisterPlugin(test::EnabledRegistration(command), expired);
    EXPECT_EQ(renewed.status, RegisterStatus::kRegistered);
    const auto current = catalog.Find(command.instanceId, expired);
    if (!current) {
        FAIL() << "未取得预期的实例或容量预留";
        return;
    }
    EXPECT_EQ(current->activeInvocations, 1U);
    EXPECT_GT(current->heartbeatDeadline, expired);
    EXPECT_FALSE(catalog.Reserve(Selection(command), 1, expired));
    catalog.Release(*held);
    const auto available = catalog.Reserve(Selection(command), 1, expired);
    if (!available) {
        FAIL() << "旧信用释放后实例不可预留";
        return;
    }
    EXPECT_EQ(available->instanceId, command.instanceId);
    catalog.Release(*available);
}

TEST(PluginReleaseCatalog, DuplicateInstanceCannotChangeCapacityOrEndpointAndOtherPluginCannotStealEndpoint)
{
    PluginCatalog catalog;
    const node_execution::TimePoint now{};
    auto command = Command("first", "127.0.0.1:1");
    ASSERT_TRUE(catalog.RegisterPlugin(test::EnabledRegistration(command), now).IsSuccess());
    EXPECT_EQ(catalog.RegisterPlugin(test::EnabledRegistration(command), now).status, RegisterStatus::kIdempotent);
    command.advertisement.publishedLimits.maxActiveExecutions = 2;
    EXPECT_EQ(catalog.RegisterPlugin(test::EnabledRegistration(command), now).status, RegisterStatus::kConflict);
    command = Command("first", "127.0.0.1:2");
    EXPECT_EQ(catalog.RegisterPlugin(test::EnabledRegistration(command), now).status, RegisterStatus::kConflict);
    command = Command("second", "127.0.0.1:1");
    command.advertisement.contract.release.pluginId = "test.other";
    EXPECT_EQ(catalog.RegisterPlugin(test::EnabledRegistration(command), now).status, RegisterStatus::kConflict);
}

TEST(PluginReleaseCatalog, OnlyLiveEligibleInstancesParticipateInDeterministicRoundRobinAndExpiry)
{
    PluginCatalog catalog({std::chrono::milliseconds(20)});
    const node_execution::TimePoint now{};
    auto first = Command("first", "127.0.0.1:1");
    const auto second = Command("second", "127.0.0.1:2");
    ASSERT_TRUE(catalog.RegisterPlugin(test::EnabledRegistration(second), now).IsSuccess());
    ASSERT_TRUE(catalog.RegisterPlugin(test::EnabledRegistration(first), now).IsSuccess());
    const auto selectedFirst = catalog.Reserve(Selection(first), 1, now);
    const auto selectedSecond = catalog.Reserve(Selection(first), 1, now);
    ASSERT_TRUE(selectedFirst);
    ASSERT_TRUE(selectedSecond);
    if (selectedFirst && selectedSecond) {
        EXPECT_EQ(selectedFirst->instanceId, "first");
        EXPECT_EQ(selectedSecond->instanceId, "second");
    }
    const auto expired = now + std::chrono::milliseconds(20);
    EXPECT_FALSE(catalog.Reserve(Selection(first), 1, expired));
    EXPECT_EQ(catalog.Expire(expired).size(), 2U);
    EXPECT_TRUE(catalog.Capture(expired).plugins.empty());
    EXPECT_TRUE(catalog.RegisterPlugin(test::EnabledRegistration(first), expired).IsSuccess());
    EXPECT_EQ(catalog.Clear(node_execution::PluginRemovalReason::kWorkerStopping).size(), 1U);
    EXPECT_FALSE(catalog.Reserve(Selection(first), 1, expired));
}

}  // namespace
TEST(PluginReleaseCatalog, ReservationsFollowHeterogeneousCapacityAndFenceLateRelease)
{
    PluginCatalog catalog;
    const node_execution::TimePoint now{};
    auto first = Command("first", "127.0.0.1:1");
    auto second = Command("second", "127.0.0.1:2");
    first.advertisement.publishedLimits.maxActiveExecutions = 1;
    first.advertisement.publishedLimits.maxQueuedTasks = 0;
    second.advertisement.publishedLimits.maxActiveExecutions = 3;
    second.advertisement.publishedLimits.maxQueuedTasks = 0;
    ASSERT_TRUE(catalog.RegisterPlugin(test::EnabledRegistration(first), now).IsSuccess());
    ASSERT_TRUE(catalog.RegisterPlugin(test::EnabledRegistration(second), now).IsSuccess());
    std::vector<node_execution::PluginTarget> targets;
    for (int index = 0; index < 4; ++index) {
        auto target = catalog.Reserve(Selection(first), 1, now);
        ASSERT_TRUE(target);
        if (target) {
            targets.push_back(std::move(*target));
        }
    }
    EXPECT_EQ(std::count_if(targets.begin(), targets.end(), [](const auto& t) { return t.instanceId == "first"; }), 1);
    EXPECT_FALSE(catalog.Reserve(Selection(first), 1, now));
    catalog.Release({first.instanceId, first.rpcEndpoint, {}, {}});
    const auto available = catalog.Reserve(Selection(first), 1, now);
    ASSERT_TRUE(available);
    if (available) {
        EXPECT_EQ(available->instanceId, first.instanceId);
    }
    auto replacement = Command("replacement", first.rpcEndpoint);
    replacement.advertisement.publishedLimits = first.advertisement.publishedLimits;
    ASSERT_TRUE(catalog.RegisterPlugin(test::EnabledRegistration(replacement), now).IsSuccess());
    ASSERT_TRUE(catalog.Reserve(Selection(first), 1, now));
    catalog.Release({first.instanceId, first.rpcEndpoint, {}, {}});
    EXPECT_FALSE(catalog.Reserve(Selection(first), 1, now));
}

TEST(PluginReleaseCatalog, RejectedRetiredIdentityPreservesCurrentEndpoint)
{
    PluginCatalog catalog;
    const node_execution::TimePoint now{};
    auto first = Command("old", "127.0.0.1:1");
    ASSERT_TRUE(catalog.RegisterPlugin(test::EnabledRegistration(first), now).IsSuccess());
    const auto held = catalog.Reserve(Selection(first), 1, now, first.instanceId);
    if (!held) {
        FAIL() << "旧实例预留失败";
        return;
    }
    const auto second = Command("new", first.rpcEndpoint);
    ASSERT_TRUE(catalog.RegisterPlugin(test::EnabledRegistration(second), now).IsSuccess());
    first.instanceName = "冲突的旧实例展示名";
    EXPECT_EQ(catalog.RegisterPlugin(test::EnabledRegistration(first), now).status, RegisterStatus::kConflict);
    EXPECT_TRUE(catalog.Contains({second.rpcEndpoint, second.instanceId}, now));
    EXPECT_EQ(catalog.Count(now), 1U);
    auto selected = catalog.Reserve(Selection(second), 1, now, second.instanceId);
    EXPECT_TRUE(selected);
    catalog.Release(*held);
    EXPECT_TRUE(catalog.Contains({second.rpcEndpoint, second.instanceId}, now));
    if (selected) {
        catalog.Release(*selected);
    }
}

}  // namespace dcp

namespace dcp {
namespace {
TEST(PluginReleaseCatalog, DelayedReplacedUuidNeverTakesBackEndpointAfterCreditReturns)
{
    const node_execution::TimePoint now{};
    for (const bool holdOldCredit : {false, true}) {
        SCOPED_TRACE(holdOldCredit);
        PluginCatalog catalog;
        auto first = Command("old", "127.0.0.1:1");
        first.advertisement = test::ConfigureSingleOperation(first.advertisement, "echo.copy", 1024, 4096);
        ASSERT_TRUE(catalog.RegisterPlugin(first, now).IsSuccess());
        std::optional<node_execution::PluginTarget> held;
        if (holdOldCredit) {
            held = catalog.Reserve(Selection(first), 1, now);
            ASSERT_TRUE(held);
        }
        auto second = first;
        second.instanceId = "new";
        ASSERT_TRUE(catalog.RegisterPlugin(second, now).IsChanged());
        auto current = catalog.Reserve(Selection(second), 1, now);
        if (!current) {
            FAIL() << "未取得预期的实例或容量预留";
            return;
        }
        EXPECT_EQ(catalog.RegisterPlugin(first, now).status, RegisterStatus::kConflict);
        if (held) {
            catalog.Release(*held);
        }
        EXPECT_EQ(catalog.RegisterPlugin(first, now).status, RegisterStatus::kConflict);
        EXPECT_FALSE(catalog.Reserve(Selection(second), 1, now));
        EXPECT_TRUE(catalog.Contains({second.rpcEndpoint, second.instanceId}, now));
        catalog.Release(*current);
        auto available = catalog.Reserve(Selection(second), 1, now);
        if (!available) {
            FAIL() << "未取得预期的实例或容量预留";
            return;
        }
        catalog.Release(*available);
        catalog.Clear(node_execution::PluginRemovalReason::kWorkerStopping);
        EXPECT_EQ(catalog.RegisterPlugin(first, now).status, RegisterStatus::kConflict);
        EXPECT_TRUE(catalog.RegisterPlugin(second, now).IsChanged());
    }
}

TEST(PluginReleaseCatalog, SweptEndpointHistoryRejectsDelayedUuidAndKeepsFrozenCurrentIdentity)
{
    PluginCatalog catalog({std::chrono::milliseconds(10)});
    const node_execution::TimePoint now{};
    const auto expired = now + std::chrono::milliseconds(10);
    auto first = Command("old", "127.0.0.1:1");
    ASSERT_TRUE(catalog.RegisterPlugin(test::EnabledRegistration(first), now).IsSuccess());
    ASSERT_EQ(catalog.Expire(expired).size(), 1U);
    auto changed = first;
    changed.instanceName = "同 UUID 不应更改冻结信息";
    EXPECT_EQ(catalog.RegisterPlugin(test::EnabledRegistration(changed), expired).status, RegisterStatus::kConflict);
    const auto second = Command("new", first.rpcEndpoint);
    ASSERT_TRUE(catalog.RegisterPlugin(test::EnabledRegistration(second), expired).IsSuccess());
    EXPECT_EQ(catalog.RegisterPlugin(test::EnabledRegistration(first), expired).status, RegisterStatus::kConflict);
    EXPECT_TRUE(catalog.Contains({second.rpcEndpoint, second.instanceId}, expired));
}

TEST(PluginReleaseCatalog, ReplacingAlreadyRemovedIdentityKeepsFenceAndCreditWithoutAnotherRemoval)
{
    enum class Removal
    {
        kExplicit,
        kExpiry,
        kClear,
    };
    for (const auto removal : {Removal::kExplicit, Removal::kExpiry, Removal::kClear}) {
        SCOPED_TRACE(static_cast<int>(removal));
        PluginCatalog catalog({std::chrono::milliseconds(10)});
        auto now = node_execution::TimePoint{};
        auto first = Command("old", "127.0.0.1:1");
        first.advertisement = test::ConfigureSingleOperation(first.advertisement, "echo.copy", 1024, 4096);
        ASSERT_TRUE(catalog.RegisterPlugin(first, now).IsChanged());
        const auto held = catalog.Reserve(Selection(first), 1, now);
        if (!held) {
            FAIL() << "未取得预期的实例或容量预留";
            return;
        }
        if (removal == Removal::kExplicit) {
            ASSERT_TRUE(catalog.Remove(
                {first.rpcEndpoint, first.instanceId}, node_execution::PluginRemovalReason::kCalculateTransportFailed
            ));
        } else if (removal == Removal::kExpiry) {
            now += std::chrono::milliseconds(10);
            ASSERT_EQ(catalog.Expire(now).size(), 1U);
        } else {
            ASSERT_EQ(catalog.Clear(node_execution::PluginRemovalReason::kWorkerStopping).size(), 1U);
        }
        auto second = first;
        second.instanceId = "new";
        const auto replacement = catalog.RegisterPlugin(second, now);
        ASSERT_TRUE(replacement.IsChanged());
        EXPECT_FALSE(replacement.replaced);
        EXPECT_EQ(catalog.RegisterPlugin(first, now).status, RegisterStatus::kConflict);
        const auto current = catalog.Reserve(Selection(second), 1, now);
        if (!current) {
            FAIL() << "未取得预期的实例或容量预留";
            return;
        }
        catalog.Release(*held);
        EXPECT_FALSE(catalog.Reserve(Selection(second), 1, now));
        EXPECT_TRUE(catalog.Contains({second.rpcEndpoint, second.instanceId}, now));
        catalog.Release(*current);
        const auto available = catalog.Reserve(Selection(second), 1, now);
        if (!available) {
            FAIL() << "未取得预期的实例或容量预留";
            return;
        }
        catalog.Release(*available);
        EXPECT_TRUE(catalog.Expire(now).empty());
    }
}

TEST(PluginReleaseCatalog, ReplacementIdentityLimitRejectsWithoutEvictingOldFences)
{
    PluginCatalog catalog;
    const node_execution::TimePoint now{};
    auto current = Command("generation-0", "127.0.0.1:1");
    ASSERT_TRUE(catalog.RegisterPlugin(test::EnabledRegistration(current), now).IsSuccess());
    for (std::size_t index = 1; index <= PluginCatalog::kMaxReplacedIdentities; ++index) {
        current.instanceId = "generation-" + std::to_string(index);
        ASSERT_TRUE(catalog.RegisterPlugin(test::EnabledRegistration(current), now).IsChanged()) << index;
    }
    auto overflow = current;
    overflow.instanceId = "overflow";
    EXPECT_EQ(catalog.RegisterPlugin(test::EnabledRegistration(overflow), now).status, RegisterStatus::kConflict);
    EXPECT_TRUE(catalog.Contains({current.rpcEndpoint, current.instanceId}, now));
    auto oldest = current;
    oldest.instanceId = "generation-0";
    EXPECT_EQ(catalog.RegisterPlugin(test::EnabledRegistration(oldest), now).status, RegisterStatus::kConflict);
    catalog.Clear(node_execution::PluginRemovalReason::kWorkerStopping);
    EXPECT_EQ(catalog.RegisterPlugin(test::EnabledRegistration(overflow), now).status, RegisterStatus::kConflict);
    EXPECT_EQ(catalog.RegisterPlugin(test::EnabledRegistration(oldest), now).status, RegisterStatus::kConflict);
    EXPECT_TRUE(catalog.RegisterPlugin(test::EnabledRegistration(current), now).IsChanged());
}

TEST(PluginReleaseCatalog, EndpointIdentityLimitIsNotResetByExpiryOrClear)
{
    PluginCatalog catalog({std::chrono::milliseconds(10)});
    const node_execution::TimePoint now{};
    for (std::size_t index = 0; index < PluginCatalog::kMaxEndpointIdentities; ++index) {
        const auto command = Command("instance-" + std::to_string(index), "127.0.0.1:" + std::to_string(10000 + index));
        ASSERT_TRUE(catalog.RegisterPlugin(test::EnabledRegistration(command), now).IsChanged()) << index;
    }
    const auto overflow = Command("overflow", "127.0.0.1:1");
    EXPECT_EQ(catalog.RegisterPlugin(test::EnabledRegistration(overflow), now).status, RegisterStatus::kConflict);
    const auto expired = now + std::chrono::milliseconds(10);
    EXPECT_EQ(catalog.Expire(expired).size(), PluginCatalog::kMaxEndpointIdentities);
    EXPECT_TRUE(catalog.Clear(node_execution::PluginRemovalReason::kWorkerStopping).empty());
    EXPECT_EQ(catalog.RegisterPlugin(test::EnabledRegistration(overflow), expired).status, RegisterStatus::kConflict);
    const auto original = Command("instance-0", "127.0.0.1:10000");
    EXPECT_TRUE(catalog.RegisterPlugin(test::EnabledRegistration(original), expired).IsChanged());
}
}  // namespace
}  // namespace dcp
