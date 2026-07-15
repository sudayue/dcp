/*
DCP 分布式计算平台
基于 brpc 和 protobuf 构建

本程序为自由软件，遵循 GPL-3.0 许可证
*/

#include <atomic>
#include <chrono>
#include <memory>
#include <string>
#include <thread>

#include <brpc/closure_guard.h>
#include <brpc/server.h>
#include <gtest/gtest.h>

#include "RegistrationSession.h"
#include "plugin_registry.pb.h"

namespace dcp {
namespace {

class FakeRegistryService final : public dcp::worker::v1::ModelRegistryService
{
public:
    void RegisterModel(google::protobuf::RpcController* /*controller*/,
                       const dcp::worker::v1::RegisterModelRequest* /*request*/,
                       dcp::worker::v1::RegisterModelResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard doneGuard(done);
        const int count = registerCount.fetch_add(1, std::memory_order_relaxed) + 1;
        hasLease.store(true, std::memory_order_release);
        response->set_code(0);
        response->set_generation(static_cast<std::uint64_t>(count));
        response->set_lease_token("lease-" + std::to_string(count));
        response->set_lease_ttl_ms(150);
    }

    void RenewModel(google::protobuf::RpcController* /*controller*/,
                    const dcp::worker::v1::RenewModelRequest* /*request*/,
                    dcp::worker::v1::RenewModelResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard doneGuard(done);
        renewCount.fetch_add(1, std::memory_order_relaxed);
        if (!hasLease.load(std::memory_order_acquire)) {
            response->set_code(409);
            response->set_message("租约不存在");
            return;
        }
        response->set_code(0);
        response->set_lease_ttl_ms(150);
    }

    void UnregisterModel(google::protobuf::RpcController* /*controller*/,
                         const dcp::worker::v1::UnregisterModelRequest* /*request*/,
                         dcp::worker::v1::UnregisterModelResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard doneGuard(done);
        unregisterCount.fetch_add(1, std::memory_order_relaxed);
        hasLease.store(false, std::memory_order_release);
        response->set_code(0);
    }

    std::atomic<int> registerCount{0};
    std::atomic<int> renewCount{0};
    std::atomic<int> unregisterCount{0};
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
    options.registrationRequest.set_plugin_id("test-plugin");
    options.registrationRequest.set_instance_id("test-instance");
    options.registrationRequest.set_port(9001);
    options.registrationRequest.set_advertised_endpoint("127.0.0.1:9001");
    options.registrationRequest.set_metadata_digest("test-digest");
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

    ASSERT_TRUE(WaitUntil([&]() { return replacementService.registerCount.load() >= 1; }, std::chrono::seconds(2)));
    EXPECT_TRUE(session.IsRegistered());
    session.Stop();
    EXPECT_EQ(replacementService.unregisterCount.load(), 1);
}

}  // namespace
}  // namespace dcp
