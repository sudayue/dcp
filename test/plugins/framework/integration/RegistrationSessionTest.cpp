#include "support/PluginRegistrationTestSupport.h"
/**
 * @file RegistrationSessionTest.cpp
 * @brief Plugin v3 注册与心跳会话集成测试
 */

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <future>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>

#include <brpc/closure_guard.h>
#include <brpc/server.h>
#include <gtest/gtest.h>

#include "contracts/PluginContract.h"
#include "plugin_registration_service.pb.h"
#include "plugins/framework/registration/PluginRegistrationClient.h"
#include "plugins/framework/registration/RegistrationSession.h"
#include "support/ScopeExit.h"

namespace dcp {
namespace {

class FakeRegistry final : public dcp::node::v13::PluginRegistrationService
{
public:
    void RegisterPlugin(
        google::protobuf::RpcController*, const dcp::common::v13::PluginInstanceAdvertisement*,
        dcp::common::v13::RegisterPluginResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard doneGuard(done);
        m_v3RegisterCount.fetch_add(1, std::memory_order_relaxed);
        {
            std::unique_lock<std::mutex> lock(m_mutex);
            m_registerEntered = true;
            m_condition.notify_all();
            m_condition.wait(lock, [this]() { return !m_blockRegister || m_releaseRegister; });
        }
        int failures = m_failuresRemaining.load(std::memory_order_relaxed);
        if (failures > 0) {
            m_failuresRemaining.fetch_sub(1, std::memory_order_relaxed);

            response->set_success(false);
            response->set_message("模拟注册失败");
            return;
        }
        m_registered.store(true, std::memory_order_release);

        response->set_success(true);
        response->set_message("ok");
    }

    void PluginHeartbeat(
        google::protobuf::RpcController*, const dcp::common::v13::PluginHeartbeatRequest*,
        dcp::common::v13::PluginHeartbeatResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard doneGuard(done);
        m_heartbeatCount.fetch_add(1, std::memory_order_relaxed);

        response->set_registered(m_registered.exchange(true, std::memory_order_acq_rel));
    }

    void LoseRegistration() { m_registered.store(false, std::memory_order_release); }

    bool WaitForRegister()
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        return m_condition.wait_for(lock, std::chrono::seconds(2), [this]() { return m_registerEntered; });
    }

    void ReleaseRegister()
    {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_releaseRegister = true;
        }
        m_condition.notify_all();
    }

    std::atomic<int> m_v3RegisterCount{0};
    std::atomic<int> m_heartbeatCount{0};
    std::atomic<int> m_failuresRemaining{0};
    bool m_blockRegister = false;

private:
    std::atomic<bool> m_registered{false};
    std::mutex m_mutex;
    std::condition_variable m_condition;
    bool m_registerEntered = false;
    bool m_releaseRegister = false;
};

class RegistryServer
{
public:
    explicit RegistryServer(FakeRegistry& service)
        : m_service(service)
    {
    }
    ~RegistryServer() { Stop(); }

    bool Start()
    {
        brpc::ServiceOptions options;
        options.ownership = brpc::SERVER_DOESNT_OWN_SERVICE;
        return m_server.AddService(static_cast<dcp::node::v13::PluginRegistrationService*>(&m_service), options) == 0 &&
               m_server.Start("127.0.0.1:0", nullptr) == 0;
    }

    void Stop()
    {
        m_server.Stop(0);
        m_server.Join();
    }

    std::string Endpoint() const { return "127.0.0.1:" + std::to_string(m_server.listen_address().port); }

private:
    FakeRegistry& m_service;
    brpc::Server m_server;
};

RegistrationSessionOptions MakeOptions()
{
    RegistrationSessionOptions options;
    options.heartbeatInterval = std::chrono::milliseconds(30);
    options.initialRetryBackoff = std::chrono::milliseconds(10);
    return options;
}

RegistrationTransport MakeTransport(const std::string& nodeEndpoint)
{
    const PluginRegistrationClientOptions client{nodeEndpoint, 1000};
    PluginAdvertisement descriptor;
    descriptor.publishedLimits = {1, 64, 64 * 1024 * 1024, 16 * 1024 * 1024, 64 * 1024 * 1024};
    descriptor.contract.release.pluginId = "model.bellhop";
    descriptor.displayName = "Bellhop 声场模型";
    descriptor.contract.release.version = "1.5";
    descriptor.contract.operations = {{"model.invoke", PayloadEncoding::kJson, PayloadEncoding::kJson}};
    return PreparePluginRegistration(
        client, {"123e4567-e89b-42d3-a456-426614174000", "127.0.0.1:9001", "bellhop-test",
                 test::EnableAllOperations(descriptor)}
    );
}

bool WaitUntil(const std::function<bool()>& predicate, std::chrono::milliseconds timeout)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        if (predicate()) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return predicate();
}

TEST(RegistrationSessionTest, RegistersAndSendsHeartbeats)
{
    FakeRegistry registry;
    RegistryServer server(registry);
    ASSERT_TRUE(server.Start());
    RegistrationSession session(MakeOptions(), MakeTransport(server.Endpoint()));
    ASSERT_TRUE(session.Start());
    ASSERT_TRUE(WaitUntil([&registry]() { return registry.m_heartbeatCount.load() >= 2; }, std::chrono::seconds(2)));
    EXPECT_EQ(1, registry.m_v3RegisterCount.load());
    session.Stop();
    EXPECT_FALSE(session.IsRegistered());
}

TEST(RegistrationSessionTest, LostHeartbeatTriggersFullReregistration)
{
    FakeRegistry registry;
    RegistryServer server(registry);
    ASSERT_TRUE(server.Start());
    RegistrationSession session(MakeOptions(), MakeTransport(server.Endpoint()));
    ASSERT_TRUE(session.Start());
    registry.LoseRegistration();
    ASSERT_TRUE(WaitUntil([&registry]() { return registry.m_v3RegisterCount.load() >= 2; }, std::chrono::seconds(2)));
    session.Stop();
}

TEST(RegistrationSessionTest, InitialFailureRetriesInBackground)
{
    FakeRegistry registry;
    registry.m_failuresRemaining.store(2);
    RegistryServer server(registry);
    ASSERT_TRUE(server.Start());
    RegistrationSession session(MakeOptions(), MakeTransport(server.Endpoint()));
    EXPECT_TRUE(session.Start());
    EXPECT_TRUE(WaitUntil(
        [&]() { return registry.m_v3RegisterCount.load() >= 3 && session.IsRegistered(); }, std::chrono::seconds(2)
    ));
    session.Stop();
}

TEST(RegistrationSessionTest, StopDuringInitialRegisterLeavesNoThread)
{
    FakeRegistry registry;
    registry.m_blockRegister = true;
    RegistryServer server(registry);
    ASSERT_TRUE(server.Start());
    RegistrationSession session(MakeOptions(), MakeTransport(server.Endpoint()));
    auto starter = std::async(std::launch::async, [&] { return session.Start(); });
    test::ScopeExit startCleanup([&] {
        registry.ReleaseRegister();
        session.Stop();
        if (starter.valid()) {
            test::RequireTestDrain(
                starter.wait_for(std::chrono::seconds(2)) == std::future_status::ready, "登记会话启动等待"
            );
        }
    });
    ASSERT_TRUE(registry.WaitForRegister());
    auto stopper = std::async(std::launch::async, [&] { session.Stop(); });
    test::ScopeExit stopCleanup([&] {
        registry.ReleaseRegister();
        if (stopper.valid()) {
            test::RequireTestDrain(
                stopper.wait_for(std::chrono::seconds(2)) == std::future_status::ready, "登记会话停止等待"
            );
        }
    });
    registry.ReleaseRegister();
    ASSERT_EQ(starter.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    ASSERT_EQ(stopper.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    // 并发 Start/Stop 可按任一先后顺序线性化；Stop 返回后必须已排空。
    static_cast<void>(starter.get());
    stopper.get();
    EXPECT_FALSE(session.IsRegistered());
}

TEST(RegistrationSessionTest, IsolatesTransportExceptionsAndAllowsStateQueries)
{
    std::atomic<int> attempts{0};
    RegistrationSession* observer = nullptr;
    RegistrationTransport transport;
    transport.registerPlugin = [&] {
        EXPECT_FALSE(observer->IsRegistered());
        if (++attempts == 1) {
            throw std::runtime_error("模拟注册传输异常");
        }
        return RegistrationAttempt{true, true, {}};
    };
    transport.heartbeat = [&] {
        EXPECT_TRUE(observer->IsRegistered());
        return RegistrationAttempt{true, true, {}};
    };
    RegistrationSession session(MakeOptions(), std::move(transport));
    observer = &session;
    EXPECT_TRUE(session.Start());
    EXPECT_TRUE(WaitUntil([&] { return session.IsRegistered(); }, std::chrono::seconds(1)));
    EXPECT_EQ(attempts.load(), 2);
    session.Stop();
}

TEST(RegistrationSessionTest, StopWaitersRemainBoundToTheirGenerationDuringRestart)
{
    std::promise<void> heartbeatEntered;
    std::promise<void> releaseHeartbeat;
    auto released = releaseHeartbeat.get_future().share();
    std::atomic<int> heartbeats{0};
    RegistrationTransport transport;
    transport.registerPlugin = [] { return RegistrationAttempt{true, true, {}}; };
    transport.heartbeat = [&] {
        if (++heartbeats == 1) {
            heartbeatEntered.set_value();
            released.wait();
        }
        return RegistrationAttempt{true, true, {}};
    };
    RegistrationSession session(MakeOptions(), std::move(transport));
    EXPECT_TRUE(session.Start());
    auto entered = heartbeatEntered.get_future();
    const bool reached = entered.wait_for(std::chrono::seconds(1)) == std::future_status::ready;
    EXPECT_TRUE(reached);
    auto firstStop = std::async(std::launch::async, [&] { session.Stop(); });
    const bool stopping = WaitUntil([&] { return !session.IsRegistered(); }, std::chrono::seconds(1));
    EXPECT_TRUE(stopping);
    auto secondStop = std::async(std::launch::async, [&] { session.Stop(); });
    auto restart = std::async(std::launch::async, [&] { return session.Start(); });
    releaseHeartbeat.set_value();
    EXPECT_EQ(firstStop.wait_for(std::chrono::seconds(1)), std::future_status::ready);
    EXPECT_EQ(secondStop.wait_for(std::chrono::seconds(1)), std::future_status::ready);
    EXPECT_EQ(restart.wait_for(std::chrono::seconds(1)), std::future_status::ready);
    firstStop.get();
    secondStop.get();
    EXPECT_TRUE(restart.get());
    session.Stop();
    EXPECT_FALSE(session.IsRegistered());
}

TEST(RegistrationSessionTest, ReadinessWaitObservesBackgroundRegistrationAndKeepsAsyncStart)
{
    std::atomic<bool> accepted{false};
    RegistrationTransport transport;
    transport.registerPlugin = [&] { return RegistrationAttempt{true, accepted.load(), {}}; };
    transport.heartbeat = transport.registerPlugin;
    RegistrationSession session(MakeOptions(), std::move(transport));
    ASSERT_TRUE(session.Start());
    EXPECT_FALSE(session.IsRegistered());
    auto waiting = std::async(std::launch::async, [&] {
        return session.WaitUntilRegistered(std::chrono::steady_clock::now() + std::chrono::seconds(2));
    });
    accepted = true;
    ASSERT_EQ(waiting.wait_for(std::chrono::seconds(1)), std::future_status::ready);
    EXPECT_TRUE(waiting.get());
    session.Stop();
}

TEST(RegistrationSessionTest, ReadinessWaitHasDeadlineAndInterruptsWithoutStoppingTheSession)
{
    RegistrationTransport transport;
    transport.registerPlugin = [] { return RegistrationAttempt{true, false, {}}; };
    transport.heartbeat = transport.registerPlugin;
    RegistrationSession session(MakeOptions(), std::move(transport));
    ASSERT_TRUE(session.Start());
    EXPECT_FALSE(session.WaitUntilRegistered(std::chrono::steady_clock::now() + std::chrono::milliseconds(20)));
    EXPECT_FALSE(session.WaitUntilRegistered(std::chrono::steady_clock::now() + std::chrono::seconds(2), [&] {
        EXPECT_FALSE(session.IsRegistered());
        return true;
    }));
    session.Stop();
}

TEST(RegistrationSessionTest, ReadinessWaitCannotObserveTheNextSuccessfulGeneration)
{
    RegistrationTransport transport;
    transport.registerPlugin = [] { return RegistrationAttempt{true, true, {}}; };
    transport.heartbeat = transport.registerPlugin;
    RegistrationSession session(MakeOptions(), std::move(transport));
    ASSERT_TRUE(session.Start());
    std::promise<void> entered;
    std::promise<void> release;
    const auto released = release.get_future().share();
    bool wasReleased = false;
    const auto releaseWaiter = [&] {
        if (!wasReleased) {
            wasReleased = true;
            release.set_value();
        }
    };
    auto waiting = std::async(std::launch::async, [&] {
        return session.WaitUntilRegistered(std::chrono::steady_clock::now() + std::chrono::seconds(2), [&] {
            entered.set_value();
            released.wait();
            return false;
        });
    });
    test::ScopeExit cleanup([&] {
        releaseWaiter();
        session.Stop();
        if (waiting.valid()) {
            test::RequireTestDrain(
                waiting.wait_for(std::chrono::seconds(1)) == std::future_status::ready, "登记代次等待回调"
            );
        }
    });
    ASSERT_EQ(entered.get_future().wait_for(std::chrono::seconds(1)), std::future_status::ready);
    session.Stop();
    ASSERT_TRUE(session.Start());
    releaseWaiter();
    ASSERT_EQ(waiting.wait_for(std::chrono::seconds(1)), std::future_status::ready);
    EXPECT_FALSE(waiting.get());
    EXPECT_TRUE(session.IsRegistered());
    session.Stop();
}

TEST(RegistrationSessionTest, StopWakesReadinessWaitBeforeItsDeadline)
{
    RegistrationTransport transport;
    transport.registerPlugin = [] { return RegistrationAttempt{true, false, {}}; };
    transport.heartbeat = transport.registerPlugin;
    RegistrationSession session(MakeOptions(), std::move(transport));
    ASSERT_TRUE(session.Start());
    auto waiting = std::async(std::launch::async, [&] {
        return session.WaitUntilRegistered(std::chrono::steady_clock::now() + std::chrono::seconds(5));
    });
    session.Stop();
    ASSERT_EQ(waiting.wait_for(std::chrono::seconds(1)), std::future_status::ready);
    EXPECT_FALSE(waiting.get());
}

TEST(RegistrationSessionTest, RejectsMissingTransportAndInvalidTimeBudget)
{
    EXPECT_THROW(RegistrationSession(MakeOptions(), {}), std::invalid_argument);
    RegistrationTransport transport;
    transport.registerPlugin = [] { return RegistrationAttempt{true, true, {}}; };
    transport.heartbeat = transport.registerPlugin;
    auto options = MakeOptions();
    options.heartbeatInterval = std::chrono::milliseconds::zero();
    EXPECT_THROW(RegistrationSession(options, transport), std::invalid_argument);
    options = MakeOptions();
    options.initialRetryBackoff = std::chrono::milliseconds(30001);
    EXPECT_THROW(RegistrationSession(options, transport), std::invalid_argument);
}

}  // namespace
}  // namespace dcp
