/**
 * @file PluginServiceTest.cpp
 * @brief PluginService 统一业务入口单元测试
 */

#include <atomic>
#include <chrono>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "Plugin/PluginClient.h"
#include "Plugin/PluginDirectory.h"
#include "Plugin/PluginService.h"

namespace dcp {
namespace {

worker::RegisterPluginCommand MakeCommand(const std::string& instanceId, const std::string& endpoint,
                                          std::int64_t pluginId = 1001)
{
    worker::RegisterPluginCommand command;
    command.instanceId = instanceId;
    command.rpcEndpoint = endpoint;
    command.processId = 12345;
    command.protocolVersion = 3;
    command.descriptor.pluginId = pluginId;
    command.descriptor.kind = worker::PluginKind::kHost;
    command.descriptor.contractDigest = "digest-" + std::to_string(pluginId);
    command.descriptor.capabilities = {"calculate"};
    return command;
}

class PluginServiceTest : public ::testing::Test
{
protected:
    PluginServiceOptions MakeOptions() const
    {
        PluginServiceOptions options;
        options.probeInterval = std::chrono::milliseconds(50);
        options.failureThreshold = 2;
        options.leaseCleanupInterval = std::chrono::milliseconds(10);
        return options;
    }

    void SetUp() override { m_service = std::make_unique<PluginService>(MakeOptions(), m_directory, m_client); }

    void TearDown() override
    {
        m_service->Stop();
        m_service.reset();
    }

    PluginDirectory m_directory;
    PluginClient m_client;
    std::unique_ptr<PluginService> m_service;
};

TEST_F(PluginServiceTest, StartStopLifecycle)
{
    EXPECT_EQ(PluginServiceState::kCreated, m_service->GetState());
    ASSERT_TRUE(m_service->Start());
    EXPECT_EQ(PluginServiceState::kRunning, m_service->GetState());

    m_service->Stop();
    EXPECT_EQ(PluginServiceState::kStopped, m_service->GetState());
}

TEST_F(PluginServiceTest, StartIsIdempotent)
{
    ASSERT_TRUE(m_service->Start());
    ASSERT_TRUE(m_service->Start());
    EXPECT_EQ(PluginServiceState::kRunning, m_service->GetState());
}

TEST_F(PluginServiceTest, SelectDelegatesToDirectory)
{
    // 直接通过 Directory 注册（绕过 Handshake）
    ASSERT_EQ(RegisterStatus::kRegistered, m_directory.Register(MakeCommand("instance-a", "127.0.0.1:9001")).status);

    auto target = m_service->Select("host/1001");
    ASSERT_TRUE(target.has_value());
    EXPECT_EQ("instance-a", target->instanceId);
    EXPECT_EQ("127.0.0.1:9001", target->rpcEndpoint);
}

TEST_F(PluginServiceTest, SelectReturnsNulloptForUnknownRoute)
{
    EXPECT_FALSE(m_service->Select("host/9999").has_value());
}

TEST_F(PluginServiceTest, CaptureProjectionDelegatesToDirectory)
{
    ASSERT_EQ(RegisterStatus::kRegistered, m_directory.Register(MakeCommand("instance-a", "127.0.0.1:9001")).status);

    auto projection = m_service->CaptureProjection();
    EXPECT_EQ(1U, projection.plugins.size());
    EXPECT_EQ("instance-a", projection.plugins.front().instanceId);
}

TEST_F(PluginServiceTest, UnregisterRemovesAndNotifiesCallback)
{
    ASSERT_EQ(RegisterStatus::kRegistered, m_directory.Register(MakeCommand("instance-a", "127.0.0.1:9001")).status);

    std::vector<worker::PluginRemoved> removedEvents;
    PluginServiceOptions options = MakeOptions();
    options.removedCallback = [&removedEvents](const worker::PluginRemoved& removed) {
        removedEvents.push_back(removed);
    };
    PluginService service(options, m_directory, m_client);

    ASSERT_TRUE(service.Unregister("instance-a"));
    ASSERT_EQ(1U, removedEvents.size());
    EXPECT_EQ("instance-a", removedEvents.front().instance.instanceId);
    EXPECT_EQ(worker::PluginRemovalReason::kExplicitUnregister, removedEvents.front().reason);
    EXPECT_EQ(0U, service.PluginCount());
}

TEST_F(PluginServiceTest, UnregisterFailsForUnknownInstance)
{
    EXPECT_FALSE(m_service->Unregister("nonexistent"));
}

TEST_F(PluginServiceTest, EvictRemovesAndNotifiesCallback)
{
    ASSERT_EQ(RegisterStatus::kRegistered, m_directory.Register(MakeCommand("instance-a", "127.0.0.1:9001")).status);

    std::vector<worker::PluginRemoved> removedEvents;
    PluginServiceOptions options = MakeOptions();
    options.removedCallback = [&removedEvents](const worker::PluginRemoved& removed) {
        removedEvents.push_back(removed);
    };
    PluginService service(options, m_directory, m_client);

    const auto instance = m_directory.Find("instance-a");
    ASSERT_TRUE(instance.has_value());
    const worker::PluginLeaseToken token{instance->instanceId, instance->rpcEndpoint, instance->leaseDeadline};
    auto removed = service.Evict(token, worker::PluginRemovalReason::kExecutionQueryFailed);
    ASSERT_TRUE(removed.has_value());
    ASSERT_EQ(1U, removedEvents.size());
    EXPECT_EQ(worker::PluginRemovalReason::kExecutionQueryFailed, removedEvents.front().reason);
    EXPECT_EQ(0U, service.PluginCount());
}

TEST_F(PluginServiceTest, AlgorithmsChangedCallbackFiresOnUnregister)
{
    ASSERT_EQ(RegisterStatus::kRegistered, m_directory.Register(MakeCommand("instance-a", "127.0.0.1:9001")).status);

    int callbackCount = 0;
    PluginServiceOptions options = MakeOptions();
    options.algorithmsChangedCallback = [&callbackCount]() { ++callbackCount; };
    PluginService service(options, m_directory, m_client);

    ASSERT_TRUE(service.Unregister("instance-a"));
    EXPECT_EQ(1, callbackCount);
}

TEST_F(PluginServiceTest, CallbackExceptionDoesNotAffectRemoval)
{
    ASSERT_EQ(RegisterStatus::kRegistered, m_directory.Register(MakeCommand("instance-a", "127.0.0.1:9001")).status);

    PluginServiceOptions options = MakeOptions();
    options.removedCallback = [](const worker::PluginRemoved&) { throw std::runtime_error("removed boom"); };
    options.algorithmsChangedCallback = []() { throw std::runtime_error("changed boom"); };
    PluginService service(options, m_directory, m_client);

    // 回调异常被隔离：注销与目录清理不受影响
    EXPECT_TRUE(service.Unregister("instance-a"));
    EXPECT_EQ(0U, service.PluginCount());
}

TEST_F(PluginServiceTest, StopClearsDirectoryAndNotifies)
{
    ASSERT_EQ(RegisterStatus::kRegistered, m_directory.Register(MakeCommand("instance-a", "127.0.0.1:9001")).status);
    ASSERT_EQ(RegisterStatus::kRegistered, m_directory.Register(MakeCommand("instance-b", "127.0.0.1:9002")).status);

    std::vector<worker::PluginRemoved> removedEvents;
    PluginServiceOptions options = MakeOptions();
    options.removedCallback = [&removedEvents](const worker::PluginRemoved& removed) {
        removedEvents.push_back(removed);
    };
    PluginService service(options, m_directory, m_client);
    ASSERT_TRUE(service.Start());

    service.Stop();
    EXPECT_EQ(2U, removedEvents.size());
    EXPECT_EQ(0U, service.PluginCount());
}

TEST_F(PluginServiceTest, RenewDelegatesToDirectory)
{
    ASSERT_EQ(RegisterStatus::kRegistered, m_directory.Register(MakeCommand("instance-a", "127.0.0.1:9001")).status);

    EXPECT_TRUE(m_service->Renew("instance-a"));
    EXPECT_FALSE(m_service->Renew("nonexistent"));
}

TEST_F(PluginServiceTest, PluginCountReflectsDirectory)
{
    EXPECT_EQ(0U, m_service->PluginCount());
    ASSERT_EQ(RegisterStatus::kRegistered, m_directory.Register(MakeCommand("instance-a", "127.0.0.1:9001")).status);
    EXPECT_EQ(1U, m_service->PluginCount());
}

TEST(PluginServiceLeaseTest, HealthLoopExpiresLeaseAndCompletesRemovalTransaction)
{
    PluginDirectoryOptions directoryOptions;
    directoryOptions.defaultLeaseTtl = std::chrono::milliseconds(20);
    PluginDirectory directory(std::move(directoryOptions));
    PluginClient client;
    ASSERT_EQ(RegisterStatus::kRegistered,
              directory.Register(MakeCommand("instance-a", "127.0.0.1:9001")).status);

    std::atomic<int> removedCount{0};
    std::atomic<int> changedCount{0};
    std::atomic<int> removalReason{static_cast<int>(worker::PluginRemovalReason::kExplicitUnregister)};
    PluginServiceOptions options;
    options.leaseCleanupInterval = std::chrono::milliseconds(5);
    options.probeInterval = std::chrono::seconds(60);
    options.removedCallback = [&removedCount, &removalReason](const worker::PluginRemoved& removed) {
        removalReason.store(static_cast<int>(removed.reason));
        removedCount.fetch_add(1);
    };
    options.algorithmsChangedCallback = [&changedCount]() { changedCount.fetch_add(1); };
    PluginService service(options, directory, client);
    ASSERT_TRUE(service.Start());

    for (int attempt = 0; attempt < 200 && removedCount.load() == 0; ++attempt) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    service.Stop();

    EXPECT_EQ(1, removedCount.load());
    EXPECT_EQ(static_cast<int>(worker::PluginRemovalReason::kLeaseExpired), removalReason.load());
    EXPECT_EQ(1, changedCount.load());
    EXPECT_EQ(0U, directory.Count());
}

}  // namespace
}  // namespace dcp
