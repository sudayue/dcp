/** @brief 登记握手、租约、路由与执行信用回收的纯值测试。 */
#include <chrono>
#include <string>
#include <utility>

#include <gtest/gtest.h>

#include "execution/PluginCatalog.h"
#include "support/PluginRegistrationTestSupport.h"

namespace dcp {
namespace {
using node_execution::PluginRegistrationToken;
using node_execution::TimePoint;

PluginInstanceAdvertisement Command(const std::string& id = "first", const std::string& endpoint = "127.0.0.1:1")
{
    PluginInstanceAdvertisement command;
    command.instanceId = id;
    command.rpcEndpoint = endpoint;
    command.instanceName = "测试实例";
    auto& descriptor = command.advertisement;
    descriptor.publishedLimits = test::kTestPublishedLimits;
    descriptor.contract.release = {"test.echo", "1.0"};
    descriptor.displayName = "测试能力";
    descriptor.contract.operations = {{"echo.copy", PayloadEncoding::kJson, PayloadEncoding::kJson}};
    descriptor.publishedLimits.maxInputBytes = 1024;
    descriptor.publishedLimits.maxResultBytes = 4096;
    command.advertisement = test::EnableAllOperations(std::move(descriptor));
    return command;
}
PluginSelection Selection(const PluginInstanceAdvertisement& command)
{
    return {command.advertisement.contract.release, "echo.copy"};
}
RegisterResult Register(PluginCatalog& catalog, PluginInstanceAdvertisement command, TimePoint now)
{
    static std::size_t next = 0;
    const auto id = std::to_string(++next);
    const auto opened = catalog.BeginRegistration({command.instanceId, command.rpcEndpoint, "attempt-" + id}, id, now);
    if (!opened.success) {
        return {RegisterStatus::kConflict, opened.message, {}};
    }
    return catalog.RegisterPlugin(opened.sessionId, std::move(command), now);
}

TEST(PluginRegistrationSession, BeginRetriesAreBoundToAttemptAndDoNotExtendDeadline)
{
    PluginCatalog catalog;
    const TimePoint now{};
    const node_execution::PluginRegistrationAttempt attempt{"first", "127.0.0.1:1", "attempt"};
    ASSERT_TRUE(catalog.BeginRegistration(attempt, "session", now).success);
    const auto retry = catalog.BeginRegistration(attempt, "unused", now + std::chrono::seconds(9));
    ASSERT_TRUE(retry.success);
    EXPECT_EQ(retry.sessionId, "session");
    EXPECT_FALSE(catalog.BeginRegistration({"other", attempt.rpcEndpoint, attempt.attemptId}, "other", now).success);
    EXPECT_FALSE(catalog.BeginRegistration({attempt.instanceId, "127.0.0.1:2", attempt.attemptId}, "other", now).success
    );
    EXPECT_FALSE(catalog.RegisterPlugin("session", Command(), now + std::chrono::seconds(10)).IsSuccess());
    const auto fresh = catalog.BeginRegistration(attempt, "new-session", now + std::chrono::seconds(10));
    ASSERT_TRUE(fresh.success);
    EXPECT_EQ(fresh.sessionId, "new-session");
}

TEST(PluginRegistrationSession, UnknownExpiredOrMismatchedTicketsCannotCreateRoutes)
{
    PluginCatalog catalog;
    const TimePoint now{};
    EXPECT_FALSE(catalog.RegisterPlugin("unknown", Command(), now).IsSuccess());
    ASSERT_TRUE(catalog.BeginRegistration({"first", "127.0.0.1:1", "attempt"}, "session", now).success);
    EXPECT_FALSE(catalog.RegisterPlugin("session", Command("other"), now).IsSuccess());
    EXPECT_FALSE(catalog.RegisterPlugin("session", Command("first", "127.0.0.1:2"), now).IsSuccess());
    EXPECT_EQ(catalog.Count(now), 0U);
    EXPECT_TRUE(catalog.CancelRegistration({"127.0.0.1:1", "first", "session"}));
    EXPECT_FALSE(catalog.RegisterPlugin("session", Command(), now).IsSuccess());
}

TEST(PluginRegistrationSession, ConcurrentAttemptsFirstCommitInvalidatesOtherTickets)
{
    PluginCatalog catalog;
    const TimePoint now{};
    ASSERT_TRUE(catalog.BeginRegistration({"first", "127.0.0.1:1", "a"}, "a", now).success);
    ASSERT_TRUE(catalog.BeginRegistration({"second", "127.0.0.1:1", "b"}, "b", now).success);
    ASSERT_TRUE(catalog.RegisterPlugin("b", Command("second"), now).IsChanged());
    EXPECT_FALSE(catalog.RegisterPlugin("a", Command(), now).IsSuccess());
    EXPECT_FALSE(catalog.BeginRegistration({"third", "127.0.0.1:1", "c"}, "c", now).success);
    EXPECT_EQ(catalog.Count(now), 1U);
    ASSERT_TRUE(catalog.Remove({"127.0.0.1:1", "second", "b"}, node_execution::PluginRemovalReason::kUnregistered));
    EXPECT_FALSE(catalog.RegisterPlugin("a", Command(), now).IsSuccess());
    EXPECT_FALSE(catalog.RegisterPlugin("b", Command("second"), now).IsSuccess());
    EXPECT_EQ(catalog.Count(now), 0U);
}

TEST(PluginRegistrationSession, DuplicateCommitIsExactAndDoesNotRenewHeartbeat)
{
    PluginCatalog catalog({std::chrono::milliseconds(20), 8});
    const TimePoint now{};
    auto command = Command();
    const auto registered = Register(catalog, command, now);
    ASSERT_TRUE(registered.IsChanged());
    const auto retry =
        catalog.RegisterPlugin(registered.instance.sessionId, command, now + std::chrono::milliseconds(9));
    EXPECT_EQ(retry.status, RegisterStatus::kIdempotent);
    const auto current = catalog.Find(command.instanceId, now);
    if (!current) {
        FAIL() << "未找到已登记插件实例快照";
    }
    EXPECT_EQ(current->heartbeatDeadline, now + std::chrono::milliseconds(20));
    ++command.processStartTicks;
    EXPECT_FALSE(catalog.RegisterPlugin(registered.instance.sessionId, command, now).IsSuccess());
    command = Command();
    --command.advertisement.enabledOperations.front().maxInputBytes;
    // 两个声明都超过节点输入上限，仍必须识别原始声明不同。
    EXPECT_FALSE(catalog.RegisterPlugin(registered.instance.sessionId, command, now).IsSuccess());
    EXPECT_FALSE(catalog.RegisterPlugin(registered.instance.sessionId, Command(), now + std::chrono::milliseconds(20))
                     .IsSuccess());
}

TEST(PluginRegistrationSession, OnlyMatchingLiveSessionCanRenewOrRemove)
{
    PluginCatalog catalog({std::chrono::milliseconds(20)});
    const TimePoint now{};
    const auto first = Register(catalog, Command(), now);
    ASSERT_TRUE(first.IsChanged());
    EXPECT_FALSE(catalog.Touch({first.instance.rpcEndpoint, first.instance.instanceId, "wrong"}, now));
    EXPECT_FALSE(catalog.Remove(
        {first.instance.rpcEndpoint, "wrong", first.instance.sessionId},
        node_execution::PluginRemovalReason::kUnregistered
    ));
    EXPECT_TRUE(catalog.Touch(first.instance, now + std::chrono::milliseconds(10)));
    EXPECT_TRUE(
        catalog.Contains({first.instance.rpcEndpoint, first.instance.instanceId}, now + std::chrono::milliseconds(20))
    );
    EXPECT_FALSE(catalog.Touch(first.instance, now + std::chrono::milliseconds(30)));
    ASSERT_EQ(catalog.Expire(now + std::chrono::milliseconds(30)).size(), 1U);
    const auto next = Register(catalog, Command(), now + std::chrono::milliseconds(30));
    ASSERT_TRUE(next.IsChanged());
    EXPECT_FALSE(catalog.Touch(first.instance, now + std::chrono::milliseconds(30)));
    EXPECT_FALSE(catalog.Remove(first.instance, node_execution::PluginRemovalReason::kCalculateTransportFailed));
    EXPECT_TRUE(
        catalog.Contains({next.instance.rpcEndpoint, next.instance.instanceId}, now + std::chrono::milliseconds(30))
    );
}

TEST(PluginRegistrationSession, UnsweptExpiredCommitReportsOldSessionOnce)
{
    PluginCatalog catalog({std::chrono::milliseconds(10)});
    const TimePoint now{};
    const auto first = Register(catalog, Command(), now);
    ASSERT_TRUE(first.IsChanged());
    const auto next = Register(catalog, Command("second"), now + std::chrono::milliseconds(10));
    ASSERT_TRUE(next.IsChanged());
    if (!next.replaced) {
        FAIL() << "新会话登记未返回被替换实例";
    }
    EXPECT_EQ(next.replaced->instance.sessionId, first.instance.sessionId);
    EXPECT_TRUE(catalog.Expire(now + std::chrono::milliseconds(10)).empty());
    EXPECT_FALSE(
        catalog.RegisterPlugin(first.instance.sessionId, Command(), now + std::chrono::milliseconds(10)).IsSuccess()
    );
}

TEST(PluginRegistrationSession, SameProcessNewSessionInheritsAllOutstandingCredit)
{
    PluginCatalog catalog;
    const TimePoint now{};
    auto command = Command();
    command.advertisement = test::ConfigureSingleOperation(command.advertisement, "echo.copy", 1024, 4096);
    const auto first = Register(catalog, command, now);
    ASSERT_TRUE(first.IsChanged());
    const auto held = catalog.Reserve(Selection(command), 1, now);
    if (!held) {
        FAIL() << "旧会话未能预留插件目标";
    }
    ASSERT_TRUE(catalog.Remove(first.instance, node_execution::PluginRemovalReason::kUnregistered));
    const auto next = Register(catalog, command, now);
    ASSERT_TRUE(next.IsChanged());
    EXPECT_FALSE(catalog.Reserve(Selection(command), 1, now));
    EXPECT_FALSE(catalog.Remove(first.instance, node_execution::PluginRemovalReason::kCalculateTransportFailed));
    catalog.Release(*held);
    EXPECT_TRUE(catalog.Reserve(Selection(command), 1, now));
}

TEST(PluginRegistrationSession, OldProcessReleaseDoesNotReturnNewProcessCredit)
{
    PluginCatalog catalog;
    const TimePoint now{};
    auto command = Command();
    command.advertisement = test::ConfigureSingleOperation(command.advertisement, "echo.copy", 1024, 4096);
    const auto first = Register(catalog, command, now);
    ASSERT_TRUE(first.IsChanged());
    const auto held = catalog.Reserve(Selection(command), 1, now);
    if (!held) {
        FAIL() << "旧进程未能预留插件目标";
    }
    ASSERT_TRUE(catalog.Remove(first.instance, node_execution::PluginRemovalReason::kUnregistered));
    command.instanceId = "new";
    ASSERT_TRUE(Register(catalog, command, now).IsChanged());
    const auto current = catalog.Reserve(Selection(command), 1, now);
    if (!current) {
        FAIL() << "新进程未能预留插件目标";
    }
    catalog.Release(*held);
    EXPECT_FALSE(catalog.Reserve(Selection(command), 1, now));
    catalog.Release(*current);
    EXPECT_TRUE(catalog.Reserve(Selection(command), 1, now));
}

TEST(PluginRegistrationSession, PendingLimitAndExpiryReturnAdmissionCapacity)
{
    PluginCatalog catalog;
    const TimePoint now{};
    for (std::size_t index = 0; index < PluginCatalog::kMaxPendingRegistrations; ++index) {
        const auto id = std::to_string(index);
        ASSERT_TRUE(catalog.BeginRegistration({id, "endpoint-" + id, id}, id, now).success);
    }
    EXPECT_FALSE(catalog.BeginRegistration({"overflow", "overflow", "overflow"}, "overflow", now).success);
    catalog.Expire(now + std::chrono::seconds(10));
    EXPECT_TRUE(catalog
                    .BeginRegistration({"overflow", "overflow", "overflow"}, "overflow", now + std::chrono::seconds(10))
                    .success);
}

TEST(PluginRegistrationSession, ActiveCapacityReturnsAfterExpiryInsteadOfKeepingEndpointHistory)
{
    PluginCatalog catalog({std::chrono::milliseconds(10)});
    const TimePoint now{};
    for (std::size_t index = 0; index < PluginCatalog::kMaxEndpointIdentities; ++index) {
        const auto id = std::to_string(index);
        ASSERT_TRUE(Register(catalog, Command(id, "endpoint-" + id), now).IsChanged());
    }
    EXPECT_FALSE(Register(catalog, Command("overflow", "overflow"), now).IsSuccess());
    const auto expired = now + std::chrono::milliseconds(10);
    EXPECT_EQ(catalog.Expire(expired).size(), PluginCatalog::kMaxEndpointIdentities);
    EXPECT_EQ(catalog.Count(expired), 0U);
    EXPECT_TRUE(Register(catalog, Command("overflow", "overflow"), expired).IsChanged());
}

TEST(PluginRegistrationSession, TenThousandRestartsDoNotConsumeHistoricalIdentityCapacity)
{
    PluginCatalog catalog;
    const TimePoint now{};
    for (std::size_t index = 0; index < 10000; ++index) {
        const auto id = std::to_string(index);
        const auto registered = Register(catalog, Command(id, "endpoint-" + id), now);
        ASSERT_TRUE(registered.IsChanged()) << index;
        ASSERT_TRUE(catalog.Remove(registered.instance, node_execution::PluginRemovalReason::kUnregistered));
        ASSERT_EQ(catalog.Count(now), 0U);
    }
    // 删除后旧 UUID 允许发起全新握手，但旧票据永远不能恢复登记。
    EXPECT_TRUE(Register(catalog, Command("0", "endpoint-0"), now).IsChanged());
}

TEST(PluginRegistrationSession, ClearInvalidatesPendingAndActiveSessions)
{
    PluginCatalog catalog;
    const TimePoint now{};
    const auto active = Register(catalog, Command(), now);
    ASSERT_TRUE(active.IsChanged());
    ASSERT_TRUE(catalog.BeginRegistration({"other", "other", "pending"}, "pending", now).success);
    ASSERT_EQ(catalog.Clear(node_execution::PluginRemovalReason::kWorkerStopping).size(), 1U);
    EXPECT_FALSE(catalog.RegisterPlugin(active.instance.sessionId, Command(), now).IsSuccess());
    EXPECT_FALSE(catalog.RegisterPlugin("pending", Command("other", "other"), now).IsSuccess());
    EXPECT_TRUE(Register(catalog, Command(), now).IsChanged());
}

TEST(PluginReleaseCatalog, ExactReleaseOperationAndInputLimitsParticipateInSelection)
{
    PluginCatalog catalog({std::chrono::seconds(15), 16});
    const TimePoint now{};
    const auto command = Command();
    ASSERT_TRUE(Register(catalog, command, now).IsChanged());
    const auto target = catalog.Reserve(Selection(command), 16, now);
    if (!target) {
        FAIL() << "未能预留输入上限对应的插件目标";
    }
    EXPECT_EQ(target->operation.maxInputBytes, 16U);
    EXPECT_FALSE(catalog.Reserve(Selection(command), 17, now));
    auto selection = Selection(command);
    selection.release.version += "+other";
    EXPECT_FALSE(catalog.Reserve(selection, 1, now));
    selection = Selection(command);
    selection.operation = "missing";
    EXPECT_FALSE(catalog.Reserve(selection, 1, now));
    const auto projection = catalog.Capture(now);
    ASSERT_EQ(projection.plugins.size(), 1U);
    EXPECT_EQ(projection.plugins.front().advertisement.enabledOperations.front().maxInputBytes, 16U);
}

TEST(PluginReleaseCatalog, ConflictingReleaseRejectedWithoutChangingCurrentRoute)
{
    PluginCatalog catalog;
    const TimePoint now{};
    const auto first = Command();
    ASSERT_TRUE(Register(catalog, first, now).IsChanged());
    for (const auto* version : {"1.0.0", "v1.0", "1.0+build"}) {
        auto command = Command("second", "127.0.0.1:2");
        command.advertisement.contract.release.version = version;
        EXPECT_FALSE(Register(catalog, command, now).IsSuccess());
        EXPECT_EQ(catalog.Count(now), 1U);
    }
    auto second = Command("second", "127.0.0.1:2");
    second.advertisement.contract.release.version = "2.0";
    EXPECT_TRUE(Register(catalog, second, now).IsChanged());
}

TEST(PluginReleaseCatalog, HeterogeneousCapacityAndPinnedSelectionRemainIsolated)
{
    PluginCatalog catalog;
    const TimePoint now{};
    auto first = Command();
    first.advertisement = test::ConfigureSingleOperation(first.advertisement, "echo.copy", 1024, 4096, 1);
    auto second = Command("second", "127.0.0.1:2");
    second.advertisement = test::ConfigureSingleOperation(second.advertisement, "echo.copy", 1024, 4096, 3);
    const auto original = Register(catalog, first, now);
    ASSERT_TRUE(original.IsChanged());
    ASSERT_TRUE(Register(catalog, second, now).IsChanged());
    const auto held = catalog.Reserve(Selection(first), 1, now, first.instanceId);
    if (!held) {
        FAIL() << "首个插件实例未能取得预留目标";
    }
    EXPECT_FALSE(catalog.Reserve(Selection(first), 1, now, first.instanceId));
    for (int index = 0; index < 3; ++index) {
        EXPECT_TRUE(catalog.Reserve(Selection(first), 1, now, second.instanceId));
    }
    EXPECT_FALSE(catalog.Reserve(Selection(first), 1, now));
    ASSERT_TRUE(catalog.Remove(original.instance, node_execution::PluginRemovalReason::kUnregistered));
    EXPECT_FALSE(catalog.Reserve(Selection(first), 1, now, first.instanceId));
    catalog.Release(*held);
}

TEST(PluginReleaseCatalog, InvalidDeclarationCannotBeHiddenByInputClamp)
{
    PluginCatalog catalog({std::chrono::seconds(15), 8});
    auto command = Command();
    command.advertisement.enabledOperations.front().maxInputBytes = 2048;
    EXPECT_EQ(Register(catalog, command, TimePoint{}).status, RegisterStatus::kInvalid);
    EXPECT_EQ(catalog.Count(TimePoint{}), 0U);
}

TEST(PluginReleaseCatalog, EnabledSubsetsRouteWithoutChangingCompleteRelease)
{
    PluginCatalog catalog;
    const TimePoint now{};
    auto first = Command();
    first.advertisement.contract.operations.push_back({"echo.other", PayloadEncoding::kJson, PayloadEncoding::kJson});
    first.advertisement = test::ConfigureSingleOperation(first.advertisement, "echo.copy", 1024, 4096);
    auto second = first;
    second.instanceId = "second";
    second.rpcEndpoint = "127.0.0.1:2";
    second.advertisement = test::ConfigureSingleOperation(second.advertisement, "echo.other", 1024, 4096);
    ASSERT_TRUE(Register(catalog, first, now).IsChanged());
    ASSERT_TRUE(Register(catalog, second, now).IsChanged());
    auto copy = catalog.Reserve(Selection(first), 1, now);
    if (!copy) {
        FAIL() << "首个操作实例未能取得预留目标";
    }
    EXPECT_EQ(copy->instanceId, first.instanceId);
    const PluginSelection other{first.advertisement.contract.release, "echo.other"};
    auto alternate = catalog.Reserve(other, 1, now);
    if (!alternate) {
        FAIL() << "替代操作实例未能取得预留目标";
    }
    EXPECT_EQ(alternate->instanceId, second.instanceId);
    const auto snapshot = catalog.CaptureAdvertisements(now).instances;
    ASSERT_EQ(snapshot.size(), 2U);
    for (const auto& instance : snapshot) {
        EXPECT_EQ(instance.advertisement.contract.operations.size(), 2U);
        EXPECT_EQ(instance.advertisement.enabledOperations.size(), 1U);
    }
    catalog.Release(*copy);
    catalog.Release(*alternate);
}

TEST(PluginReleaseCatalog, OnlyLiveEligibleInstancesParticipateInRoundRobinAndExpiry)
{
    PluginCatalog catalog({std::chrono::milliseconds(10)});
    const TimePoint now{};
    const auto first = Command();
    const auto second = Command("second", "127.0.0.1:2");
    ASSERT_TRUE(Register(catalog, first, now).IsChanged());
    ASSERT_TRUE(Register(catalog, second, now + std::chrono::milliseconds(5)).IsChanged());
    const auto selectionTime = now + std::chrono::milliseconds(5);
    auto selected = catalog.Reserve(Selection(first), 1, selectionTime);
    if (!selected) {
        FAIL() << "轮询未返回首个可用实例";
    }
    EXPECT_EQ(selected->instanceId, first.instanceId);
    catalog.Release(*selected);
    selected = catalog.Reserve(Selection(first), 1, selectionTime);
    if (!selected) {
        FAIL() << "轮询未返回第二个可用实例";
    }
    EXPECT_EQ(selected->instanceId, second.instanceId);
    catalog.Release(*selected);
    const auto expired = now + std::chrono::milliseconds(10);
    selected = catalog.Reserve(Selection(first), 1, expired);
    if (!selected) {
        FAIL() << "过期清理前未返回存活实例";
    }
    EXPECT_EQ(selected->instanceId, second.instanceId);
    EXPECT_FALSE(catalog.Reserve(Selection(first), 1, expired, first.instanceId));
    EXPECT_EQ(catalog.Expire(expired).size(), 1U);
    EXPECT_EQ(catalog.Count(expired), 1U);
    catalog.Release(*selected);
}

TEST(PluginReleaseCatalog, RouteBucketsRemainIsolatedAcrossRemovalAndClear)
{
    PluginCatalog catalog;
    const TimePoint now{};
    const auto first = Command();
    auto other = Command("other", "127.0.0.1:2");
    other.advertisement.contract.release.pluginId = "test.other";
    auto version = Command("version", "127.0.0.1:3");
    version.advertisement.contract.release.version = "2.0";
    const auto registered = Register(catalog, first, now);
    ASSERT_TRUE(registered.IsChanged());
    ASSERT_TRUE(Register(catalog, other, now).IsChanged());
    ASSERT_TRUE(Register(catalog, version, now).IsChanged());
    auto held = catalog.Reserve(Selection(first), 1, now);
    if (!held) {
        FAIL() << "撤销前的插件实例未能取得预留目标";
    }
    ASSERT_TRUE(catalog.Remove(registered.instance, node_execution::PluginRemovalReason::kUnregistered));
    EXPECT_FALSE(catalog.Reserve(Selection(first), 1, now));
    auto otherTarget = catalog.Reserve(Selection(other), 1, now);
    auto versionTarget = catalog.Reserve(Selection(version), 1, now);
    if (!otherTarget) {
        FAIL() << "其他操作的预留目标缺失";
    }
    if (!versionTarget) {
        FAIL() << "其他版本的预留目标缺失";
    }
    catalog.Release(*held);
    catalog.Release(*otherTarget);
    catalog.Release(*versionTarget);
    EXPECT_EQ(catalog.Clear(node_execution::PluginRemovalReason::kWorkerStopping).size(), 2U);
    EXPECT_FALSE(catalog.Reserve(Selection(other), 1, now));
    EXPECT_FALSE(catalog.Reserve(Selection(version), 1, now));
    EXPECT_TRUE(Register(catalog, other, now).IsChanged());
}
}  // namespace
}  // namespace dcp
