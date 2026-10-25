#include "support/PluginRegistrationTestSupport.h"
/**
 * @file RegistrationSessionTest.cpp
 * @brief 登记、续租和准确注销生命周期集成测试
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
#include "dcp/ProtocolVersion.h"
#include "infra/identity/Uuid.h"
#include "plugin_registration_service.pb.h"
#include "plugins/framework/registration/PluginRegistrationClient.h"
#include "plugins/framework/registration/RegistrationSession.h"
#include "support/ScopeExit.h"

namespace dcp {
namespace {

class FakeRegistry final : public dcp::node::PluginRegistrationService
{
public:
    void BeginPluginRegistration(
        google::protobuf::RpcController*, const dcp::common::BeginPluginRegistrationRequest*,
        dcp::common::BeginPluginRegistrationResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard doneGuard(done);
        response->set_protocol_version(protocol::kRpcVersion);
        response->set_success(true);
        response->set_session_id(GenerateUuidV4());
        m_beginCount.fetch_add(1, std::memory_order_relaxed);
    }

    void ClosePluginRegistration(
        google::protobuf::RpcController*, const dcp::common::ClosePluginRegistrationRequest*,
        dcp::common::ClosePluginRegistrationResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard doneGuard(done);
        m_registered.store(false, std::memory_order_release);
        m_closeCount.fetch_add(1, std::memory_order_relaxed);
        response->set_closed(true);
    }

    void RegisterPlugin(
        google::protobuf::RpcController*, const dcp::common::RegisterPluginRequest*,
        dcp::common::RegisterPluginResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard doneGuard(done);
        response->set_protocol_version(responseVersion.load(std::memory_order_relaxed));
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
        google::protobuf::RpcController*, const dcp::common::PluginHeartbeatRequest*,
        dcp::common::PluginHeartbeatResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard doneGuard(done);
        m_heartbeatCount.fetch_add(1, std::memory_order_relaxed);

        response->set_registered(m_registered.exchange(true, std::memory_order_acq_rel));
    }

    std::atomic<std::uint32_t> responseVersion{protocol::kRpcVersion};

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

    std::atomic<int> m_beginCount{0};
    std::atomic<int> m_closeCount{0};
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
        return m_server.AddService(static_cast<dcp::node::PluginRegistrationService*>(&m_service), options) == 0 &&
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
    EXPECT_EQ(registry.m_closeCount.load(), 1);
    session.Stop();
    EXPECT_EQ(registry.m_closeCount.load(), 1);
}

TEST(RegistrationSessionTest, VersionMismatchNeverEntersHeartbeatAndCanRecoverAfterPeerUpgrade)
{
    FakeRegistry registry;
    registry.responseVersion = protocol::kRpcVersion + 1;
    RegistryServer server(registry);
    ASSERT_TRUE(server.Start());
    RegistrationSession session(MakeOptions(), MakeTransport(server.Endpoint()));
    EXPECT_TRUE(session.Start());
    EXPECT_FALSE(session.IsRegistered());
    ASSERT_TRUE(WaitUntil([&] { return registry.m_v3RegisterCount.load() >= 2; }, std::chrono::seconds(2)));
    EXPECT_EQ(registry.m_heartbeatCount.load(), 0);
    registry.responseVersion = protocol::kRpcVersion;
    EXPECT_TRUE(WaitUntil([&] { return registry.m_heartbeatCount.load() > 0; }, std::chrono::seconds(2)));
    EXPECT_TRUE(session.IsRegistered());
    session.Stop();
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
    EXPECT_EQ(registry.m_closeCount.load(), 1);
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

TEST(RegistrationSessionTest, HeartbeatNetworkFailureDoesNotStartNewRegistration)
{
    std::atomic<int> registrations{0};
    std::atomic<int> heartbeats{0};
    std::atomic<int> closes{0};
    RegistrationTransport transport;
    transport.registerPlugin = [&] {
        ++registrations;
        return RegistrationAttempt{true, true, {}};
    };
    transport.heartbeat = [&] {
        ++heartbeats;
        return RegistrationAttempt{false, false, "模拟续租网络失败"};
    };
    transport.closeRegistration = [&] {
        ++closes;
        return RegistrationAttempt{true, true, {}};
    };
    RegistrationSession session(MakeOptions(), std::move(transport));
    ASSERT_TRUE(session.Start());
    ASSERT_TRUE(WaitUntil([&] { return heartbeats.load() >= 3; }, std::chrono::seconds(2)));
    EXPECT_EQ(registrations.load(), 1);
    EXPECT_TRUE(session.IsRegistered());
    session.Stop();
    EXPECT_EQ(closes.load(), 1);
}

TEST(RegistrationSessionTest, StopWaitsForCloseAndDoesNotHoldStateMutex)
{
    std::promise<void> closeEntered;
    std::promise<void> releaseClose;
    auto released = releaseClose.get_future().share();
    std::atomic<int> closes{0};
    RegistrationSession* observer = nullptr;
    RegistrationTransport transport;
    transport.registerPlugin = [] { return RegistrationAttempt{true, true, {}}; };
    transport.heartbeat = transport.registerPlugin;
    transport.closeRegistration = [&] {
        EXPECT_FALSE(observer->IsRegistered());
        ++closes;
        closeEntered.set_value();
        released.wait();
        return RegistrationAttempt{true, true, {}};
    };
    RegistrationSession session(MakeOptions(), std::move(transport));
    observer = &session;
    ASSERT_TRUE(session.Start());
    auto firstStop = std::async(std::launch::async, [&] { session.Stop(); });
    auto entered = closeEntered.get_future();
    const bool reached = entered.wait_for(std::chrono::seconds(1)) == std::future_status::ready;
    EXPECT_TRUE(reached);
    auto secondStop = std::async(std::launch::async, [&] { session.Stop(); });
    EXPECT_EQ(firstStop.wait_for(std::chrono::milliseconds(20)), std::future_status::timeout);
    EXPECT_EQ(secondStop.wait_for(std::chrono::milliseconds(20)), std::future_status::timeout);
    releaseClose.set_value();
    ASSERT_EQ(firstStop.wait_for(std::chrono::seconds(1)), std::future_status::ready);
    ASSERT_EQ(secondStop.wait_for(std::chrono::seconds(1)), std::future_status::ready);
    firstStop.get();
    secondStop.get();
    EXPECT_EQ(closes.load(), 1);
}

TEST(RegistrationSessionTest, StopAfterUnconfirmedCommitStillClosesAndIsolatesCloseException)
{
    std::atomic<int> closes{0};
    RegistrationTransport transport;
    transport.registerPlugin = [] { return RegistrationAttempt{false, false, "已提交但响应丢失"}; };
    transport.heartbeat = [] { return RegistrationAttempt{true, false, {}}; };
    transport.closeRegistration = [&]() -> RegistrationAttempt {
        ++closes;
        throw std::runtime_error("模拟注销异常");
    };
    RegistrationSession session(MakeOptions(), std::move(transport));
    ASSERT_TRUE(session.Start());
    EXPECT_FALSE(session.IsRegistered());
    EXPECT_NO_THROW(session.Stop());
    EXPECT_EQ(closes.load(), 1);
    EXPECT_NO_THROW(session.Stop());
    EXPECT_EQ(closes.load(), 1);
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
