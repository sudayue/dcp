/** @brief 并发目录、会话和预留所有权的登记会话测试。 */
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
#include "support/PluginRegistrationTestSupport.h"

namespace dcp {
namespace {
PluginInstanceAdvertisement Command(const std::string& id = "first", const std::string& endpoint = "127.0.0.1:9200")
{
    PluginInstanceAdvertisement command;
    command.instanceId = id;
    command.rpcEndpoint = endpoint;
    command.instanceName = "测试实例";
    command.advertisement = test::TestDescriptor();
    command.advertisement = test::ConfigureSingleOperation(command.advertisement, "echo.copy", 1024, 4096);
    return command;
}

TEST(PluginDirectoryTest, ProcessIdentityAndOriginalDeclarationAreFrozenPerSession)
{
    PluginDirectory directory;
    auto command = Command();
    command.processId = 123;
    command.processStartTicks = 456;
    const auto registered = test::RegisterPlugin(directory, command);
    ASSERT_TRUE(registered.IsChanged());
    EXPECT_EQ(directory.RegisterPlugin(registered.instance.sessionId, command).status, RegisterStatus::kIdempotent);
    ++command.processStartTicks;
    EXPECT_EQ(directory.RegisterPlugin(registered.instance.sessionId, command).status, RegisterStatus::kConflict);
    const auto current = directory.Find(command.instanceId);
    if (!current) {
        FAIL() << "登记后缺少插件实例快照";
    }
    EXPECT_EQ(current->processId, 123U);
    EXPECT_EQ(current->processStartTicks, 456U);
}

TEST(PluginDirectoryTest, PendingSessionsRespectCancelExpiryCommitAndClear)
{
    auto now = node_execution::TimePoint{};

    PluginDirectoryOptions options;

    options.clockNow = [&] { return now; };
    PluginDirectory directory(options);
    const auto begin = directory.BeginRegistration({"first", "127.0.0.1:9200", "first"});
    ASSERT_TRUE(begin.success);

    const auto duplicate = directory.BeginRegistration({"first", "127.0.0.1:9200", "first"});
    EXPECT_EQ(duplicate.sessionId, begin.sessionId);
    EXPECT_TRUE(directory.CancelRegistration({"127.0.0.1:9200", "first", begin.sessionId}));
    ASSERT_TRUE(directory.BeginRegistration({"first", "127.0.0.1:9200", "expiry"}).success);
    now += std::chrono::seconds(10);
    EXPECT_TRUE(directory.Expire().empty());
    const auto first = directory.BeginRegistration({"first", "127.0.0.1:9200", "a"});
    const auto second = directory.BeginRegistration({"second", "127.0.0.1:9200", "b"});
    ASSERT_TRUE(first.success);
    ASSERT_TRUE(second.success);
    ASSERT_TRUE(directory.RegisterPlugin(first.sessionId, Command()).IsChanged());
    EXPECT_FALSE(directory.RegisterPlugin(second.sessionId, Command("second")).IsSuccess());
    directory.Clear(node_execution::PluginRemovalReason::kWorkerStopping);
}

TEST(PluginDirectoryTest, RemovedAdvertisementAllowsReservationTailToExit)
{
    PluginDirectoryOptions options;

    PluginDirectory directory(options);
    const auto first = test::RegisterPlugin(directory, Command());
    ASSERT_TRUE(first.IsChanged());

    auto held = directory.Reserve(test::TestSelection(), 1);
    ASSERT_TRUE(held);
    ASSERT_TRUE(directory.Remove(first.instance, node_execution::PluginRemovalReason::kUnregistered));
    EXPECT_EQ(directory.Count(), 0U);
    EXPECT_TRUE(directory.CaptureAdvertisements()->empty());
    held.reset();
}

TEST(PluginDirectoryTest, AdvertisementCacheUsesLeaseBoundaryAndSuccessfulChangesOnly)
{
    auto now = node_execution::TimePoint{};
    PluginDirectoryOptions options;
    options.heartbeatTimeout = std::chrono::milliseconds(10);
    options.clockNow = [&] { return now; };
    PluginDirectory directory(options);
    const auto command = Command();
    const auto registered = test::RegisterPlugin(directory, command);
    ASSERT_TRUE(registered.IsChanged());
    const auto first = directory.CaptureAdvertisements();
    EXPECT_EQ(directory.CaptureAdvertisements(), first);
    now += std::chrono::milliseconds(5);
    ASSERT_TRUE(directory.Touch(registered.instance));
    EXPECT_EQ(directory.CaptureAdvertisements(), first);
    EXPECT_EQ(directory.RegisterPlugin(registered.instance.sessionId, command).status, RegisterStatus::kIdempotent);
    EXPECT_EQ(directory.CaptureAdvertisements(), first);
    now += std::chrono::milliseconds(5);
    const auto refreshed = directory.CaptureAdvertisements();
    EXPECT_NE(refreshed, first);
    ASSERT_EQ(refreshed->size(), 1U);
    now += std::chrono::milliseconds(5);
    EXPECT_TRUE(directory.CaptureAdvertisements()->empty());
    now -= std::chrono::milliseconds(1);
    EXPECT_EQ(directory.CaptureAdvertisements()->size(), 1U);
    ASSERT_TRUE(directory.Remove(registered.instance, node_execution::PluginRemovalReason::kUnregistered));
    const auto empty = directory.CaptureAdvertisements();
    EXPECT_TRUE(empty->empty());
    ASSERT_TRUE(test::RegisterPlugin(directory, Command("second", "127.0.0.1:9201")).IsChanged());
    const auto added = directory.CaptureAdvertisements();
    EXPECT_NE(added, empty);
    ASSERT_EQ(added->size(), 1U);
    EXPECT_EQ(added->front().instanceId, "second");
    ASSERT_EQ(directory.Clear(node_execution::PluginRemovalReason::kWorkerStopping).size(), 1U);
    EXPECT_TRUE(directory.CaptureAdvertisements()->empty());
    EXPECT_EQ(first->size(), 1U);
}

TEST(PluginDirectoryTest, BackwardsHeartbeatDoesNotShortenTheCachedLease)
{
    auto now = node_execution::TimePoint{} + std::chrono::milliseconds(10);
    PluginDirectoryOptions options;
    options.heartbeatTimeout = std::chrono::milliseconds(10);
    options.clockNow = [&] { return now; };
    PluginDirectory directory(options);
    const auto registered = test::RegisterPlugin(directory, Command());
    ASSERT_TRUE(registered.IsChanged());
    now -= std::chrono::milliseconds(10);
    const auto frozen = directory.CaptureAdvertisements();
    now += std::chrono::milliseconds(5);
    ASSERT_TRUE(directory.Touch(registered.instance));
    now += std::chrono::milliseconds(14);
    EXPECT_EQ(directory.CaptureAdvertisements(), frozen);
    EXPECT_TRUE(directory.Reserve(test::TestSelection(), 1));
    now += std::chrono::milliseconds(1);
    EXPECT_TRUE(directory.CaptureAdvertisements()->empty());
}

TEST(PluginDirectoryTest, SharedAdvertisementSnapshotSurvivesDirectoryLifetime)
{
    PluginDirectoryOptions options;

    auto directory = std::make_unique<PluginDirectory>(options);
    ASSERT_TRUE(test::RegisterPlugin(*directory, Command()).IsChanged());
    auto snapshot = directory->CaptureAdvertisements();
    ASSERT_EQ(snapshot->size(), 1U);
    directory.reset();
    EXPECT_EQ(snapshot->front().instanceId, "first");
    snapshot.reset();
}

TEST(PluginDirectoryTest, ReservationMoveAndExceptionReturnExactlyOneCredit)
{
    static_assert(!std::is_copy_constructible_v<PluginReservation>);
    static_assert(std::is_nothrow_move_constructible_v<PluginReservation>);
    PluginDirectory directory;
    ASSERT_TRUE(test::RegisterPlugin(directory, Command()).IsChanged());
    {
        auto first = directory.Reserve(test::TestSelection(), 1);
        if (!first) {
            FAIL() << "首次预留未返回插件目标";
        }
        auto moved = std::move(*first);
        first.reset();
        EXPECT_FALSE(directory.Reserve(test::TestSelection(), 1));
    }
    EXPECT_THROW(
        ([&] {
            auto held = directory.Reserve(test::TestSelection(), 1);
            EXPECT_TRUE(held);
            throw std::runtime_error("模拟派发异常");
        }()),
        std::runtime_error
    );
    EXPECT_TRUE(directory.Reserve(test::TestSelection(), 1));
}

TEST(PluginDirectoryTest, SameProcessNewSessionInheritsOldCreditAndRejectsOldRemoval)
{
    PluginDirectory directory;
    const auto first = test::RegisterPlugin(directory, Command());
    ASSERT_TRUE(first.IsChanged());
    auto held = directory.Reserve(test::TestSelection(), 1);
    ASSERT_TRUE(held);
    ASSERT_TRUE(directory.Remove(first.instance, node_execution::PluginRemovalReason::kUnregistered));
    const auto current = test::RegisterPlugin(directory, Command());
    ASSERT_TRUE(current.IsChanged());
    EXPECT_FALSE(directory.Reserve(test::TestSelection(), 1));
    EXPECT_FALSE(directory.Touch(first.instance));
    EXPECT_FALSE(directory.Remove(first.instance, node_execution::PluginRemovalReason::kCalculateTransportFailed));
    held.reset();
    EXPECT_TRUE(directory.Reserve(test::TestSelection(), 1));
}

TEST(PluginDirectoryTest, TenThousandRegistrationsLeaveNoActiveInstances)
{
    PluginDirectoryOptions options;

    PluginDirectory directory(options);
    for (int index = 0; index < 10000; ++index) {
        const auto id = std::to_string(index);
        const auto registered = test::RegisterPlugin(directory, Command(id, "endpoint-" + id));
        ASSERT_TRUE(registered.IsChanged()) << index;
        ASSERT_TRUE(directory.Remove(registered.instance, node_execution::PluginRemovalReason::kUnregistered));
        ASSERT_EQ(directory.Count(), 0U) << index;
    }
}

TEST(PluginDirectoryTest, ExpiryRemovesOnlyExpiredSession)
{
    auto now = node_execution::TimePoint{};
    PluginDirectoryOptions options;
    options.heartbeatTimeout = std::chrono::milliseconds(10);
    options.clockNow = [&] { return now; };
    PluginDirectory directory(options);
    ASSERT_TRUE(test::RegisterPlugin(directory, Command()).IsChanged());

    now += std::chrono::milliseconds(5);
    ASSERT_TRUE(test::RegisterPlugin(directory, Command("second", "127.0.0.1:9201")).IsChanged());

    now += std::chrono::milliseconds(5);
    const auto removed = directory.Expire();
    ASSERT_EQ(removed.size(), 1U);
    EXPECT_EQ(removed.front().instance.instanceId, "first");
    ASSERT_TRUE(directory.Find("second"));
}

TEST(PluginDirectoryTest, ConcurrentBeginCannotStealAlreadyActiveEndpoint)
{
    PluginDirectory directory;
    const auto registered = test::RegisterPlugin(directory, Command());
    ASSERT_TRUE(registered.IsChanged());
    std::atomic<int> accepted{0};
    std::thread first([&] {
        for (int index = 0; index < 100; ++index) {
            if (directory.BeginRegistration({"other", "127.0.0.1:9200", std::to_string(index)}).success) {
                ++accepted;
            }
        }
    });
    for (int index = 0; index < 100; ++index) {
        const auto target = directory.Reserve(test::TestSelection(), 1);
        if (!target) {
            first.join();
            FAIL() << "并发登记期间未能预留已激活实例";
        }
        EXPECT_EQ(target->Target().instanceId, "first");
    }
    first.join();
    EXPECT_EQ(accepted.load(), 0);
    EXPECT_TRUE(directory.Contains({registered.instance.rpcEndpoint, registered.instance.instanceId}));
}

TEST(PluginDirectoryTest, WorkerInputLimitIsConsistentAcrossFindSnapshotAndReservation)
{
    PluginDirectory directory({std::chrono::seconds(15), {}, 8});
    const auto command = Command();
    ASSERT_TRUE(test::RegisterPlugin(directory, command).IsChanged());
    const auto current = directory.Find(command.instanceId);
    if (!current) {
        FAIL() << "输入上限查询缺少插件实例快照";
    }
    EXPECT_EQ(current->advertisement.enabledOperations.front().maxInputBytes, 8U);
    const auto snapshot = directory.CaptureAdvertisements();
    ASSERT_EQ(snapshot->size(), 1U);
    EXPECT_EQ(snapshot->front().advertisement.enabledOperations.front().maxInputBytes, 8U);
    EXPECT_EQ(snapshot->front().advertisement.contract, command.advertisement.contract);
    EXPECT_FALSE(directory.Reserve(test::TestSelection(), 9));
    auto held = directory.Reserve(test::TestSelection(), 8);
    if (!held) {
        FAIL() << "输入上限内未能预留插件目标";
    }
    EXPECT_EQ(held->Target().operation.maxInputBytes, 8U);
}

TEST(PluginDirectoryTest, MoveAssignmentReturnsPreviousCreditBeforeTakingNewOwnership)
{
    PluginDirectory directory;
    auto command = Command();
    command.advertisement = test::ConfigureSingleOperation(command.advertisement, "echo.copy", 1024, 4096, 2);
    ASSERT_TRUE(test::RegisterPlugin(directory, command).IsChanged());
    auto first = directory.Reserve(test::TestSelection(), 1);
    auto second = directory.Reserve(test::TestSelection(), 1);
    if (!first) {
        FAIL() << "移动赋值前缺少第一个预留目标";
    }
    if (!second) {
        FAIL() << "移动赋值前缺少第二个预留目标";
    }
    EXPECT_FALSE(directory.Reserve(test::TestSelection(), 1));
    *first = std::move(*second);
    second.reset();
    auto current = directory.Find(command.instanceId);
    if (!current) {
        FAIL() << "移动赋值后缺少插件实例快照";
    }
    EXPECT_EQ(current->activeInvocations, 1U);
    first.reset();
    current = directory.Find(command.instanceId);
    if (!current) {
        FAIL() << "释放预留后缺少插件实例快照";
    }
    EXPECT_EQ(current->activeInvocations, 0U);
}
}  // namespace
}  // namespace dcp
