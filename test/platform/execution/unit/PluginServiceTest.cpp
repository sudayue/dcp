/** @brief 登记服务统一移除通知、生命周期与过期清扫测试。 */
#include <atomic>
#include <chrono>
#include <future>
#include <stdexcept>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "execution/PluginService.h"
#include "support/ExecutionFixture.h"
#include "support/PluginRegistrationTestSupport.h"

namespace dcp {
namespace {
PluginInstanceAdvertisement Command(const std::string& id = "first")
{
    PluginInstanceAdvertisement command;
    command.instanceId = id;
    command.rpcEndpoint = "127.0.0.1:9001";
    command.instanceName = "测试实例";
    command.advertisement = test::TestDescriptor();
    command.advertisement = test::ConfigureSingleOperation(command.advertisement, "echo.copy", 1024, 4096);
    return command;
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

TEST(PluginServiceTest, CloseUsesOneRemovalCallbackOutsideDirectoryLock)
{
    PluginDirectory directory;
    PluginServiceOptions options;
    std::size_t removed = 0;
    int changed = 0;
    options.removedCallback = [&](const node_execution::PluginRemoved& event) {
        EXPECT_EQ(directory.Count(), 0U);
        EXPECT_EQ(event.reason, node_execution::PluginRemovalReason::kUnregistered);
        ++removed;
    };
    options.pluginsChangedCallback = [&] { ++changed; };
    PluginService service(options, directory);
    const auto registered = test::RegisterPlugin(service, Command());
    ASSERT_TRUE(registered.IsChanged());
    auto held = service.ReserveTarget(test::TestSelection(), 1);
    ASSERT_TRUE(held);
    EXPECT_TRUE(service.Touch(registered.instance));
    EXPECT_TRUE(service.CloseRegistration(registered.instance));
    EXPECT_FALSE(service.CloseRegistration(registered.instance));
    EXPECT_EQ(removed, 1U);
    EXPECT_EQ(changed, 2);
    EXPECT_EQ(held->Target().instanceId, "first");
    held.reset();
}

TEST(PluginServiceTest, ClosingPendingDoesNotPublishAnInstanceRemoval)
{
    PluginDirectory directory;
    int notifications = 0;
    PluginServiceOptions options;
    options.removedCallback = [&](const auto&) { ++notifications; };
    options.pluginsChangedCallback = [&] { ++notifications; };
    PluginService service(options, directory);
    const auto opened = service.BeginRegistration({"first", "127.0.0.1:9001", "attempt"});
    ASSERT_TRUE(opened.success);
    const node_execution::PluginRegistrationToken token{"127.0.0.1:9001", "first", opened.sessionId};
    EXPECT_TRUE(service.CloseRegistration(token));
    EXPECT_FALSE(service.CloseRegistration(token));
    EXPECT_FALSE(service.RegisterPlugin(opened.sessionId, Command()).IsSuccess());
    EXPECT_EQ(notifications, 0);
}

TEST(PluginServiceTest, ExpiredReregistrationPublishesOldRemovalAndNewAdvertisement)
{
    auto now = node_execution::TimePoint{};
    PluginDirectoryOptions directoryOptions;
    directoryOptions.heartbeatTimeout = std::chrono::milliseconds(10);
    directoryOptions.clockNow = [&] { return now; };
    PluginDirectory directory(directoryOptions);
    int changed = 0;
    std::vector<node_execution::PluginRemoved> removed;
    PluginServiceOptions options;
    options.pluginsChangedCallback = [&] { ++changed; };
    options.removedCallback = [&](const auto& event) { removed.push_back(event); };
    PluginService service(options, directory);
    const auto first = test::RegisterPlugin(service, Command());
    ASSERT_TRUE(first.IsChanged());
    auto held = service.ReserveTarget(test::TestSelection(), 1);
    ASSERT_TRUE(held);
    now += std::chrono::milliseconds(10);
    EXPECT_FALSE(service.Touch(first.instance));
    const auto current = test::RegisterPlugin(service, Command());
    ASSERT_TRUE(current.IsChanged());
    ASSERT_EQ(removed.size(), 1U);
    EXPECT_EQ(removed.front().instance.sessionId, first.instance.sessionId);
    EXPECT_EQ(changed, 2);
    EXPECT_FALSE(service.ReserveTarget(test::TestSelection(), 1));
    EXPECT_EQ(service.RegisterPlugin(current.instance.sessionId, Command()).status, RegisterStatus::kIdempotent);
    EXPECT_EQ(changed, 2);
    EXPECT_FALSE(service.CloseRegistration(first.instance));
    held.reset();
    EXPECT_TRUE(service.ReserveTarget(test::TestSelection(), 1));
}

TEST(PluginServiceTest, NewBeginCannotReplaceActiveInstance)
{
    PluginDirectory directory;
    PluginService service({}, directory);
    const auto current = test::RegisterPlugin(service, Command());
    ASSERT_TRUE(current.IsChanged());
    EXPECT_FALSE(test::RegisterPlugin(service, Command("other")).IsSuccess());
    EXPECT_TRUE(service.IsCurrent({current.instance.rpcEndpoint, current.instance.instanceId}));
    EXPECT_EQ(service.InstanceAdvertisements()->size(), 1U);
    EXPECT_TRUE(service.CloseRegistration(current.instance));
    EXPECT_TRUE(test::RegisterPlugin(service, Command("other")).IsChanged());
}

TEST(PluginServiceTest, ThrowingCallbacksDoNotPreventRemovalOrStop)
{
    PluginDirectory directory;
    PluginServiceOptions options;
    options.removedCallback = [](const auto&) { throw std::runtime_error("移除回调异常"); };
    options.pluginsChangedCallback = [] { throw 1; };
    options.stoppingCallback = [] { throw std::runtime_error("停止回调异常"); };
    PluginService service(options, directory);
    ASSERT_TRUE(service.Start());
    const auto registered = test::RegisterPlugin(service, Command());
    ASSERT_TRUE(registered.IsChanged());
    EXPECT_TRUE(service.CloseRegistration(registered.instance));
    EXPECT_EQ(service.PluginCount(), 0U);
    EXPECT_TRUE(test::RegisterPlugin(service, Command()).IsChanged());
    service.Stop();
    EXPECT_EQ(service.GetState(), PluginServiceState::kStopped);
    EXPECT_EQ(service.PluginCount(), 0U);
}

TEST(PluginServiceTest, ExpiryLoopRemovesAndNotifies)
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
    ASSERT_TRUE(test::RegisterPlugin(service, Command()).IsChanged());
    ASSERT_TRUE(service.Start());
    for (int attempt = 0; attempt < 100 && removed == 0; ++attempt) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    service.Stop();
    EXPECT_EQ(removed.load(), 1);
    EXPECT_EQ(service.PluginCount(), 0U);
}

TEST(PluginServiceTest, ConcurrentCommitAndCloseCannotLeaveAnActiveOrPendingRegistration)
{
    auto budget = std::make_shared<memory::MemoryBudget>(256 * 1024);
    PluginDirectory directory({std::chrono::seconds(15), {}, 1024, budget});
    std::atomic<int> removals{0};
    PluginServiceOptions options;
    options.removedCallback = [&](const auto&) { ++removals; };
    PluginService service(options, directory);
    const auto command = Command();
    for (int iteration = 0; iteration < 200; ++iteration) {
        const auto opened =
            service.BeginRegistration({command.instanceId, command.rpcEndpoint, "race-" + std::to_string(iteration)});
        ASSERT_TRUE(opened.success) << opened.message;
        std::promise<void> start;
        const auto ready = start.get_future().share();
        const int before = removals.load();
        auto commit = std::async(std::launch::async, [&] {
            ready.wait();
            return service.RegisterPlugin(opened.sessionId, command).IsSuccess();
        });
        auto close = std::async(std::launch::async, [&] {
            ready.wait();
            return service.CloseRegistration({command.rpcEndpoint, command.instanceId, opened.sessionId});
        });
        start.set_value();
        const bool committed = commit.get();
        EXPECT_TRUE(close.get());
        EXPECT_EQ(directory.Count(), 0U);
        EXPECT_EQ(budget->Snapshot().usedBytes, 0U);
        EXPECT_EQ(removals.load() - before, committed ? 1 : 0);
        EXPECT_FALSE(service.RegisterPlugin(opened.sessionId, command).IsSuccess());
    }
}
}  // namespace
}  // namespace dcp
