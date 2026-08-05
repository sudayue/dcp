#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>

#include <brpc/closure_guard.h>
#include <brpc/server.h>
#include <gtest/gtest.h>

#include "plugins/Core/RegistrationSession.h"
#include "plugin_registration.pb.h"

namespace dcp {
namespace {

class FakeRegistryService final : public dcp::worker::v1::PluginRegistryService
{
public:
    void RegisterPlugin(google::protobuf::RpcController* /*controller*/,
                        const dcp::worker::v1::RegisterPluginRequest* /*request*/,
                        dcp::worker::v1::RegisterPluginResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard doneGuard(done);
        registerCount.fetch_add(1, std::memory_order_relaxed);
        const int delayMs = registerDelayMs.load(std::memory_order_relaxed);
        if (delayMs > 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(delayMs));
        }
        const int failuresRemaining = registerFailuresRemaining.load(std::memory_order_relaxed);
        if (failuresRemaining > 0) {
            registerFailuresRemaining.fetch_sub(1, std::memory_order_relaxed);
            response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_UNAVAILABLE);
            return;
        }
        hasLease.store(true, std::memory_order_release);
        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_OK);
        response->set_lease_ttl_ms(leaseTtlMs.load(std::memory_order_relaxed));
    }

    void RenewLease(google::protobuf::RpcController* /*controller*/,
                    const dcp::worker::v1::RenewLeaseRequest* /*request*/,
                    dcp::worker::v1::RenewLeaseResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard doneGuard(done);
        renewCount.fetch_add(1, std::memory_order_relaxed);
        if (!hasLease.load(std::memory_order_acquire)) {
            response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_NOT_FOUND);
            response->mutable_status()->set_message("租约不存在");
            return;
        }
        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_OK);
        response->set_lease_ttl_ms(leaseTtlMs.load(std::memory_order_relaxed));
    }

    void UnregisterPlugin(google::protobuf::RpcController* /*controller*/,
                          const dcp::worker::v1::UnregisterPluginRequest* /*request*/,
                          dcp::worker::v1::UnregisterPluginResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard doneGuard(done);
        unregisterCount.fetch_add(1, std::memory_order_relaxed);
        hasLease.store(false, std::memory_order_release);
        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_OK);
    }

    std::atomic<int> registerCount{0};
    std::atomic<int> renewCount{0};
    std::atomic<int> unregisterCount{0};
    std::atomic<int> registerFailuresRemaining{0};
    std::atomic<int> registerDelayMs{0};
    std::atomic<std::uint32_t> leaseTtlMs{150};
    std::atomic<bool> hasLease{false};
};

class RegistryServer final
{
public:
    explicit RegistryServer(FakeRegistryService* service) : m_service(service) {}

    ~RegistryServer() { Stop(); }

    bool Start(const std::string& endpoint)
    {
        if (m_server.AddService(m_service, brpc::SERVER_DOESNT_OWN_SERVICE) != 0) {
            return false;
        }
        brpc::ServerOptions options;
        options.idle_timeout_sec = -1;
        return m_server.Start(endpoint.c_str(), &options) == 0;
    }

    void Stop()
    {
        if (m_server.IsRunning()) {
            m_server.Stop(0);
            m_server.Join();
        }
    }

    std::string Endpoint() const { return "127.0.0.1:" + std::to_string(m_server.listen_address().port); }

private:
    FakeRegistryService* m_service;
    brpc::Server m_server;
};

RegistrationSessionOptions MakeSessionOptions(const std::string& workerEndpoint)
{
    RegistrationSessionOptions options;
    options.workerEndpoint = workerEndpoint;
    options.renewIntervalOverride = std::chrono::milliseconds(40);
    options.initialRetryBackoff = std::chrono::milliseconds(20);
    options.registrationRequest.set_instance_id("123e4567-e89b-42d3-a456-426614174000");
    options.registrationRequest.set_rpc_endpoint("127.0.0.1:9001");
    options.registrationRequest.set_protocol_version(3);
    options.registrationRequest.mutable_plugin_descriptor()->set_plugin_id(1);
    options.registrationRequest.mutable_plugin_descriptor()->set_type(dcp::v1::PLUGIN_TYPE_MODEL);
    options.registrationRequest.mutable_plugin_descriptor()->set_contract_digest("test-digest");
    options.registrationRequest.mutable_plugin_descriptor()->mutable_model()->set_algorithm("test");
    return options;
}

template <typename TPredicate>
bool WaitUntil(TPredicate predicate, std::chrono::milliseconds timeout)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        if (predicate()) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return predicate();
}

TEST(RegistrationSessionTest, ContinuesRenewingAndStopsInterruptibly)
{
    FakeRegistryService service;
    RegistryServer server(&service);
    ASSERT_TRUE(server.Start("127.0.0.1:0"));

    RegistrationSession session(MakeSessionOptions(server.Endpoint()));
    ASSERT_TRUE(session.Start());
    ASSERT_TRUE(WaitUntil([&]() { return service.renewCount.load() >= 2; }, std::chrono::seconds(2)));

    const auto stopStartedAt = std::chrono::steady_clock::now();
    session.Stop();
    const auto stopDuration = std::chrono::steady_clock::now() - stopStartedAt;
    EXPECT_LT(stopDuration, std::chrono::milliseconds(500));
    EXPECT_EQ(service.unregisterCount.load(), 1);
}

TEST(RegistrationSessionTest, ConfiguredRenewIntervalCannotExceedWorkerLeaseWindow)
{
    FakeRegistryService service;
    service.leaseTtlMs.store(90);
    RegistryServer server(&service);
    ASSERT_TRUE(server.Start("127.0.0.1:0"));

    auto options = MakeSessionOptions(server.Endpoint());
    options.fallbackLeaseTtl = std::chrono::milliseconds(30000);
    options.renewIntervalOverride = std::chrono::seconds(10);
    RegistrationSession session(std::move(options));

    ASSERT_TRUE(session.Start());
    EXPECT_TRUE(WaitUntil([&]() { return service.renewCount.load() >= 1; }, std::chrono::milliseconds(500)));
    session.Stop();
}

TEST(RegistrationSessionTest, WorkerRestartTriggersFullReregistration)
{
    FakeRegistryService firstService;
    auto firstServer = std::make_unique<RegistryServer>(&firstService);
    ASSERT_TRUE(firstServer->Start("127.0.0.1:0"));
    const std::string endpoint = firstServer->Endpoint();

    RegistrationSession session(MakeSessionOptions(endpoint));
    ASSERT_TRUE(session.Start());
    ASSERT_EQ(firstService.registerCount.load(), 1);

    firstServer->Stop();
    firstServer.reset();
    FakeRegistryService replacementService;
    RegistryServer replacementServer(&replacementService);
    ASSERT_TRUE(replacementServer.Start(endpoint));

    // registerCount 在服务端入口即自增（早于客户端收到响应置位 m_registered），
    // 故须同时等待 session.IsRegistered() 以消除“服务端已计数、客户端未完成”的竞态；
    // 保留 registerCount 检查可排除 Worker 重启后 m_registered 仍为旧注册 true 的误报。
    ASSERT_TRUE(WaitUntil([&]() { return replacementService.registerCount.load() >= 1 && session.IsRegistered(); },
                          std::chrono::seconds(2)));
    EXPECT_TRUE(session.IsRegistered());
    session.Stop();
    EXPECT_EQ(replacementService.unregisterCount.load(), 1);
}

TEST(RegistrationSessionTest, RetriesRegistrationAfterWorkerRejectsInitialAttempts)
{
    FakeRegistryService service;
    service.registerFailuresRemaining.store(2);
    RegistryServer server(&service);
    ASSERT_TRUE(server.Start("127.0.0.1:0"));
    auto options = MakeSessionOptions(server.Endpoint());
    options.initialRetryBackoff = std::chrono::milliseconds(20);

    RegistrationSession session(std::move(options));
    EXPECT_FALSE(session.Start());

    // 同上，兼等客户端完成注册，避免服务端入口计数早于 m_registered 置位的竞态。
    EXPECT_TRUE(WaitUntil([&]() { return service.registerCount.load() >= 3 && session.IsRegistered(); },
                          std::chrono::seconds(2)));
    EXPECT_TRUE(session.IsRegistered());
    session.Stop();
}

TEST(RegistrationSessionTest, StopDuringInitialRegisterLeavesNoBackgroundThread)
{
    FakeRegistryService service;
    service.registerDelayMs.store(100);
    RegistryServer server(&service);
    ASSERT_TRUE(server.Start("127.0.0.1:0"));

    RegistrationSession session(MakeSessionOptions(server.Endpoint()));
    bool startResult = true;
    std::thread startThread([&]() { startResult = session.Start(); });
    ASSERT_TRUE(WaitUntil([&]() { return service.registerCount.load() >= 1; }, std::chrono::seconds(1)));
    std::thread stopThread([&]() { session.Stop(); });
    startThread.join();
    stopThread.join();

    EXPECT_FALSE(startResult);
    EXPECT_FALSE(session.IsRegistered());
    EXPECT_EQ(1, service.unregisterCount.load());

    service.registerDelayMs.store(0);
    EXPECT_TRUE(session.Start());
    session.Stop();
    EXPECT_EQ(2, service.unregisterCount.load());
}

}  // namespace
}  // namespace dcp
