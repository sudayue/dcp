/** @brief 插件目录、预留与锁外通知职责测试。 */
#include <atomic>
#include <chrono>
#include <stdexcept>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "execution/PluginService.h"
#include "support/ExecutionFixture.h"
#include "support/PluginCapabilitiesTestSupport.h"

namespace dcp {
namespace {
PluginInstanceAdvertisement MakeCommand(const std::string& instanceId, const std::string& endpoint)
{
    PluginInstanceAdvertisement command;
    command.instanceId = instanceId;
    command.rpcEndpoint = endpoint;
    command.instanceName = "测试实例";
    command.advertisement.definition = test::TestDescriptor();
    return command;
}

TEST(PluginServiceTest, ReservationKeepsDirectoryAndRemovalCallbackAccessible)
{
    PluginDirectory directory;
    PluginServiceOptions options;
    std::size_t callbackCount = 0;
    options.removedCallback = [&](const node_execution::PluginRemoved&) {
        EXPECT_EQ(directory.Count(), 0U);
        ++callbackCount;
    };
    PluginService service(options, directory);
    ASSERT_TRUE(
        service.RegisterPlugin(test::EnabledRegistration(MakeCommand("instance-a", "127.0.0.1:9001"))).IsSuccess()
    );
    auto reservation = service.ReserveTarget(test::TestSelection(), 1, 1);
    ASSERT_TRUE(reservation);
    EXPECT_TRUE(service.Touch({"127.0.0.1:9001", "instance-a"}));
    EXPECT_TRUE(service.Remove({"127.0.0.1:9001", "instance-a"}, node_execution::PluginRemovalReason::kRuntimeReplaced)
    );
    EXPECT_EQ(reservation->Target().instanceId, "instance-a");
    reservation.reset();
    EXPECT_EQ(callbackCount, 1U);
}

TEST(PluginServiceTest, LifecycleIsIdempotent)
{
    PluginDirectory directory;
    PluginService service({}, directory);
    EXPECT_EQ(service.GetState(), PluginServiceState::kCreated);
    EXPECT_TRUE(service.Start());
    EXPECT_TRUE(service.Start());
    service.Stop();
    service.Stop();
    EXPECT_EQ(service.GetState(), PluginServiceState::kStopped);
}

TEST(PluginServiceTest, VerifiedRuntimeIsSelectableAndReported)
{
    PluginDirectory directory;
    PluginService service({}, directory);
    ASSERT_TRUE(
        service.RegisterPlugin(test::EnabledRegistration(MakeCommand("instance-a", "127.0.0.1:9001"))).IsSuccess()
    );
    const auto target = service.ReserveTarget(test::TestSelection(), 1, 1);
    ASSERT_TRUE(target);
    EXPECT_EQ(target->Target().instanceId, "instance-a");
    EXPECT_EQ(service.CaptureProjection().plugins.size(), 1U);
    EXPECT_EQ(service.InstanceAdvertisements().size(), 1U);
}

TEST(PluginServiceTest, ReplaceAndRemoveEmitChangeCallbacks)
{
    PluginDirectory directory;
    std::vector<node_execution::PluginRemoved> removed;
    int changed = 0;
    PluginServiceOptions options;
    options.removedCallback = [&](const auto& event) { removed.push_back(event); };
    options.pluginsChangedCallback = [&] { ++changed; };
    PluginService service(options, directory);
    ASSERT_TRUE(
        service.RegisterPlugin(test::EnabledRegistration(MakeCommand("instance-old", "127.0.0.1:9001"))).IsSuccess()
    );
    ASSERT_TRUE(
        service.RegisterPlugin(test::EnabledRegistration(MakeCommand("instance-new", "127.0.0.1:9001"))).IsSuccess()
    );
    ASSERT_TRUE(
        service.Remove({"127.0.0.1:9001", "instance-new"}, node_execution::PluginRemovalReason::kRuntimeReplaced)
    );
    ASSERT_EQ(removed.size(), 2U);
    EXPECT_EQ(removed.front().instance.instanceId, "instance-old");
    EXPECT_EQ(changed, 3);
}

TEST(PluginServiceTest, StaleTouchAndRemovalCannotAffectReplacement)
{
    PluginDirectory directory;
    PluginService service({}, directory);
    ASSERT_TRUE(
        service.RegisterPlugin(test::EnabledRegistration(MakeCommand("instance-old", "127.0.0.1:9001"))).IsSuccess()
    );
    ASSERT_TRUE(
        service.RegisterPlugin(test::EnabledRegistration(MakeCommand("instance-new", "127.0.0.1:9001"))).IsSuccess()
    );
    EXPECT_FALSE(service.Touch({"127.0.0.1:9001", "instance-old"}));
    EXPECT_FALSE(service.Remove(
        {"127.0.0.1:9001", "instance-old"}, node_execution::PluginRemovalReason::kCalculateTransportFailed
    ));
    EXPECT_TRUE(service.ReserveTarget(test::TestSelection(), 1, 1));
}

TEST(PluginServiceTest, ReservationAndComputeCreditReturnAfterTheLastOwner)
{
    PluginDirectory directory;
    PluginService service({}, directory);
    auto command = MakeCommand("instance-a", "127.0.0.1:9001");
    command.advertisement.definition.limits.maxRunning = 1;
    command.advertisement.definition.limits.maxQueued = 0;
    ASSERT_TRUE(service.RegisterPlugin(test::EnabledRegistration(command)).IsSuccess());
    auto reservation = service.ReserveTarget(test::TestSelection(), 1, 1);
    ASSERT_TRUE(reservation);
    EXPECT_FALSE(service.ReserveTarget(test::TestSelection(), 1, 1));
    reservation.reset();
    EXPECT_TRUE(service.ReserveTarget(test::TestSelection(), 1, 1));
}

TEST(PluginServiceTest, ThrowingRemovalAndChangeNotificationsCannotPreventDirectoryCommit)
{
    PluginDirectory directory;
    PluginServiceOptions options;
    options.removedCallback = [](const auto&) { throw std::runtime_error("移除回调异常"); };
    options.pluginsChangedCallback = [] { throw 1; };
    options.stoppingCallback = [] { throw std::runtime_error("停止回调异常"); };
    PluginService service(options, directory);
    ASSERT_TRUE(service.Start());
    ASSERT_TRUE(
        service.RegisterPlugin(test::EnabledRegistration(MakeCommand("instance-old", "127.0.0.1:9001"))).IsSuccess()
    );
    ASSERT_TRUE(
        service.RegisterPlugin(test::EnabledRegistration(MakeCommand("instance-new", "127.0.0.1:9001"))).IsSuccess()
    );
    EXPECT_TRUE(service.IsCurrent({"127.0.0.1:9001", "instance-new"}));
    EXPECT_TRUE(
        service.Remove({"127.0.0.1:9001", "instance-new"}, node_execution::PluginRemovalReason::kRuntimeReplaced)
    );
    service.Stop();
    EXPECT_EQ(service.GetState(), PluginServiceState::kStopped);
}

TEST(PluginServiceTest, HeartbeatExpiryLoopRemovesAndNotifies)
{
    PluginDirectoryOptions directoryOptions;
    directoryOptions.heartbeatTimeout = std::chrono::milliseconds(20);
    PluginDirectory directory(directoryOptions);
    std::atomic<int> removed{0};
    PluginServiceOptions options;
    options.expirySweepInterval = std::chrono::milliseconds(5);
    options.removedCallback = [&](const auto& event) {
        if (event.reason == node_execution::PluginRemovalReason::kHeartbeatTimeout) {
            ++removed;
        }
    };
    PluginService service(options, directory);
    ASSERT_TRUE(
        service.RegisterPlugin(test::EnabledRegistration(MakeCommand("instance-a", "127.0.0.1:9001"))).IsSuccess()
    );
    ASSERT_TRUE(service.Start());
    for (int attempt = 0; attempt < 100 && removed == 0; ++attempt) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    service.Stop();
    EXPECT_EQ(removed, 1);
    EXPECT_EQ(service.PluginCount(), 0U);
}
}  // namespace
}  // namespace dcp
