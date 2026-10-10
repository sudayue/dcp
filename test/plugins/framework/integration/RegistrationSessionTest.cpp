#include "support/PluginCapabilitiesTestSupport.h"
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

#include "plugin_registration_v6.pb.h"
#include "plugins/framework/PluginDefinition.h"
#include "plugins/framework/registration/PluginRegistrationClient.h"
#include "plugins/framework/registration/RegistrationSession.h"

namespace dcp {
namespace {

class FakeRegistry final : public dcp::node::v6::PluginRegistrationService
{
public:
    void RegisterPlugin(
        google::protobuf::RpcController*, const dcp::node::v6::RegisterPluginRequest*,
        dcp::node::v6::RegisterPluginResponse* response, google::protobuf::Closure* done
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
            response->set_protocol_version(6);
            response->set_success(false);
            response->set_message("模拟注册失败");
            return;
        }
        m_registered.store(true, std::memory_order_release);
        response->set_protocol_version(6);
        response->set_success(true);
        response->set_message("ok");
    }

    void PluginHeartbeat(
        google::protobuf::RpcController*, const dcp::node::v6::PluginHeartbeatRequest*,
        dcp::node::v6::PluginHeartbeatResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard doneGuard(done);
        m_heartbeatCount.fetch_add(1, std::memory_order_relaxed);
        response->set_protocol_version(6);
        response->set_registered(m_registered.exchange(true, std::memory_order_acq_rel));
    }

    void LoseRegistration() { m_registered.store(false, std::memory_order_release); }

    void WaitForRegister()
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        m_condition.wait(lock, [this]() { return m_registerEntered; });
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
        return m_server.AddService(static_cast<dcp::node::v6::PluginRegistrationService*>(&m_service), options) == 0 &&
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
    const PluginRegistrationClient client({nodeEndpoint, 1000});
    plugin::PluginDefinition descriptor;
    descriptor.release.pluginId = "model.bellhop";
    descriptor.metadata.displayName = "Bellhop 声场模型";
    descriptor.metadata.source = PluginSource::kExternal;
    descriptor.metadata.adapter = "model";
    descriptor.release.version = "1.5";
    descriptor.release.packageDigest.assign(64, 'a');
    descriptor.operations = {{"model.invoke", {"model.json", 1}, {"model.json", 1}}};
    RegistrationTransport transport;
    transport.registerPlugin = [client, descriptor] {
        return client.RegisterPlugin(
            descriptor, "127.0.0.1:9001", "123e4567-e89b-42d3-a456-426614174000", "bellhop-test",
            dcp::test::EnabledCapabilities(descriptor)
        );
    };
    transport.heartbeat = [client] {
        return client.PluginHeartbeat("127.0.0.1:9001", "123e4567-e89b-42d3-a456-426614174000");
    };
    return transport;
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
    std::atomic<bool> started{true};
    std::thread starter([&]() { started.store(session.Start(), std::memory_order_release); });
    registry.WaitForRegister();
    std::thread stopper([&]() { session.Stop(); });
    registry.ReleaseRegister();
    starter.join();
    stopper.join();
    // 并发 Start/Stop 可按任一先后顺序线性化；Stop 返回后必须已排空。
    (void)started.load(std::memory_order_acquire);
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
