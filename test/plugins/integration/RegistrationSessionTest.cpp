/**
 * @file RegistrationSessionTest.cpp
 * @brief Plugin v2 注册与心跳会话集成测试
 */

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

#include <brpc/closure_guard.h>
#include <brpc/server.h>
#include <gtest/gtest.h>

#include "plugins/Core/RegistrationSession.h"
#include "plugin_registration_v2.pb.h"

namespace dcp {
namespace {

class FakeRegistry final : public dcp::worker::v1::PluginRegistryService,
                           public dcp::worker::v2::PluginRegistrationService
{
public:
    void RegisterPlugin(google::protobuf::RpcController*, const dcp::worker::v1::RegisterPluginRequest*,
                        dcp::worker::v1::RegisterPluginResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard doneGuard(done);
        m_legacyRegisterCount.fetch_add(1, std::memory_order_relaxed);
        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_OK);
    }

    void RegisterPlugin(google::protobuf::RpcController*, const dcp::worker::v2::RegisterPluginRequest*,
                        dcp::worker::v2::RegisterPluginResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard doneGuard(done);
        m_v2RegisterCount.fetch_add(1, std::memory_order_relaxed);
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

    void PluginHeartbeat(google::protobuf::RpcController*, const dcp::worker::v2::PluginHeartbeatRequest*,
                         dcp::worker::v2::PluginHeartbeatResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard doneGuard(done);
        m_heartbeatCount.fetch_add(1, std::memory_order_relaxed);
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

    std::atomic<int> m_v2RegisterCount{0};
    std::atomic<int> m_legacyRegisterCount{0};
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
    explicit RegistryServer(FakeRegistry& service) : m_service(service) {}
    ~RegistryServer() { Stop(); }

    bool Start()
    {
        brpc::ServiceOptions options;
        options.ownership = brpc::SERVER_DOESNT_OWN_SERVICE;
        return m_server.AddService(static_cast<dcp::worker::v1::PluginRegistryService*>(&m_service), options) == 0 &&
               m_server.AddService(static_cast<dcp::worker::v2::PluginRegistrationService*>(&m_service), options) ==
                   0 &&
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

RegistrationSessionOptions MakeOptions(const std::string& workerEndpoint)
{
    RegistrationSessionOptions options;
    options.workerEndpoint = workerEndpoint;
    options.plugin = {{PluginType::kModel, "acoustic", 12}, "Bellhop 声场模型"};
    options.pluginEndpoint = "127.0.0.1:9001";
    options.heartbeatInterval = std::chrono::milliseconds(30);
    options.initialRetryBackoff = std::chrono::milliseconds(10);
    options.registrationRequest.set_instance_id("123e4567-e89b-42d3-a456-426614174000");
    options.registrationRequest.set_rpc_endpoint(options.pluginEndpoint);
    options.registrationRequest.set_protocol_version(3);
    auto* descriptor = options.registrationRequest.mutable_plugin_descriptor();
    descriptor->set_plugin_id(12);
    descriptor->set_type(dcp::v1::PLUGIN_TYPE_MODEL);
    descriptor->mutable_model()->set_algorithm("bellhop");
    return options;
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

TEST(RegistrationSessionTest, RegistersBothLayersAndSendsV2Heartbeats)
{
    FakeRegistry registry;
    RegistryServer server(registry);
    ASSERT_TRUE(server.Start());
    RegistrationSession session(MakeOptions(server.Endpoint()));
    ASSERT_TRUE(session.Start());
    ASSERT_TRUE(WaitUntil([&registry]() { return registry.m_heartbeatCount.load() >= 2; }, std::chrono::seconds(2)));
    EXPECT_EQ(1, registry.m_v2RegisterCount.load());
    EXPECT_EQ(1, registry.m_legacyRegisterCount.load());
    session.Stop();
    EXPECT_FALSE(session.IsRegistered());
}

TEST(RegistrationSessionTest, LostHeartbeatTriggersFullReregistration)
{
    FakeRegistry registry;
    RegistryServer server(registry);
    ASSERT_TRUE(server.Start());
    RegistrationSession session(MakeOptions(server.Endpoint()));
    ASSERT_TRUE(session.Start());
    registry.LoseRegistration();
    ASSERT_TRUE(WaitUntil([&registry]() { return registry.m_v2RegisterCount.load() >= 2; }, std::chrono::seconds(2)));
    EXPECT_GE(registry.m_legacyRegisterCount.load(), 2);
    session.Stop();
}

TEST(RegistrationSessionTest, InitialFailureRetriesInBackground)
{
    FakeRegistry registry;
    registry.m_failuresRemaining.store(2);
    RegistryServer server(registry);
    ASSERT_TRUE(server.Start());
    RegistrationSession session(MakeOptions(server.Endpoint()));
    EXPECT_FALSE(session.Start());
    EXPECT_TRUE(WaitUntil([&]() { return registry.m_v2RegisterCount.load() >= 3 && session.IsRegistered(); },
                          std::chrono::seconds(2)));
    session.Stop();
}

TEST(RegistrationSessionTest, StopDuringInitialRegisterLeavesNoThread)
{
    FakeRegistry registry;
    registry.m_blockRegister = true;
    RegistryServer server(registry);
    ASSERT_TRUE(server.Start());
    RegistrationSession session(MakeOptions(server.Endpoint()));
    std::atomic<bool> started{true};
    std::thread starter([&]() { started.store(session.Start(), std::memory_order_release); });
    registry.WaitForRegister();
    std::thread stopper([&]() { session.Stop(); });
    registry.ReleaseRegister();
    starter.join();
    stopper.join();
    EXPECT_FALSE(started.load(std::memory_order_acquire));
    EXPECT_FALSE(session.IsRegistered());
}

}  // namespace
}  // namespace dcp
