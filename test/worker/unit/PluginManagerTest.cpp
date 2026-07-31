/**
 * @file PluginManagerTest.cpp
 * @brief PluginManager 统一入口与生命周期测试
 */

#include <atomic>
#include <chrono>
#include <cerrno>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>

#include <bthread/bthread.h>
#include <brpc/closure_guard.h>
#include <brpc/server.h>
#include <gtest/gtest.h>

#include "Identity/Uuid.h"
#include "Plugin/PluginManager.h"
#include "Protocol/StructJson.h"
#include "plugins/PluginConstants.h"

namespace dcp {
namespace {

class ManagerTestPluginService final : public dcp::plugin::v1::PluginRuntimeService
{
public:
    void Handshake(google::protobuf::RpcController*, const dcp::plugin::v1::PluginHandshakeRequest* request,
                   dcp::plugin::v1::PluginHandshakeResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard doneGuard(done);
        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_OK);
        response->set_protocol_version(request->protocol_version());
        response->set_route_key(request->expected_route_key());
        response->set_instance_id(request->expected_instance_id());
        response->set_plugin_version(request->expected_plugin_version());
        response->set_metadata_digest(request->expected_metadata_digest());
    }

    void CalculateExecution(google::protobuf::RpcController*, const dcp::plugin::v1::CalculateExecutionRequest* request,
                            dcp::plugin::v1::CalculateExecutionResponse* response,
                            google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard doneGuard(done);
        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_OK);
        (*response->mutable_result()->mutable_fields())["payload"].set_string_value(request->payload_json());
    }

    void HealthCheck(google::protobuf::RpcController*, const dcp::plugin::v1::PluginHealthCheckRequest*,
                     dcp::plugin::v1::PluginHealthCheckResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard doneGuard(done);
        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_OK);
    }
};

dcp::worker::v1::RegisterPluginRequest MakeRegistrationRequest(int port)
{
    dcp::worker::v1::RegisterPluginRequest request;
    request.set_route_key("host/1001");
    request.set_instance_id(GenerateUuidV4());
    request.set_rpc_endpoint("127.0.0.1:" + std::to_string(port));
    request.set_protocol_version(kPluginProtocolVersion);
    request.set_plugin_version("1.0.0");
    request.set_metadata_digest("manager-test-digest");
    auto* descriptor = request.mutable_plugin_descriptor();
    descriptor->set_plugin_id(1001);
    descriptor->set_type(dcp::v1::PLUGIN_TYPE_HOST);
    descriptor->mutable_host()->add_capabilities("calculate");
    return request;
}

TEST(PluginManagerTest, StartFailureRollsBackAndCanRetry)
{
    int startAttempts = 0;
    PluginManagerOptions options;
    options.health.threadStarter = [&startAttempts](bthread_t* thread,
                                                    PluginHealthMonitorOptions::ThreadRoutine routine, void* argument) {
        ++startAttempts;
        if (startAttempts == 1) {
            return EAGAIN;
        }
        return bthread_start_background(thread, nullptr, routine, argument);
    };
    PluginManager manager(options);

    EXPECT_FALSE(manager.Start());
    EXPECT_TRUE(manager.Start());
    EXPECT_EQ(2, startAttempts);

    manager.Stop();
}

TEST(PluginManagerTest, StopSerializesWithInFlightStartAndRemainsReusable)
{
    std::mutex startMutex;
    std::condition_variable startCondition;
    bool firstStartEntered = false;
    bool releaseFirstStart = false;
    PluginManagerOptions options;
    options.health.threadStarter = [&](bthread_t* thread, PluginHealthMonitorOptions::ThreadRoutine routine,
                                       void* argument) {
        std::unique_lock<std::mutex> lock(startMutex);
        if (!firstStartEntered) {
            firstStartEntered = true;
            startCondition.notify_all();
            startCondition.wait(lock, [&]() { return releaseFirstStart; });
        }
        lock.unlock();
        return bthread_start_background(thread, nullptr, routine, argument);
    };
    PluginManager manager(options);
    bool startSucceeded = false;
    std::thread startThread([&]() { startSucceeded = manager.Start(); });
    {
        std::unique_lock<std::mutex> lock(startMutex);
        startCondition.wait(lock, [&]() { return firstStartEntered; });
    }
    std::atomic<bool> stopAttempted{false};
    std::thread stopThread([&]() {
        stopAttempted.store(true, std::memory_order_release);
        manager.Stop();
    });
    while (!stopAttempted.load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }
    {
        std::lock_guard<std::mutex> lock(startMutex);
        releaseFirstStart = true;
    }
    startCondition.notify_all();
    startThread.join();
    stopThread.join();

    EXPECT_TRUE(startSucceeded);
    EXPECT_TRUE(manager.Start());
    manager.Stop();
}

TEST(PluginManagerTest, OwnsRegistrationExecutionSnapshotAndStopLifecycle)
{
    ManagerTestPluginService pluginService;
    brpc::Server pluginServer;
    ASSERT_EQ(0, pluginServer.AddService(&pluginService, brpc::SERVER_DOESNT_OWN_SERVICE));
    ASSERT_EQ(0, pluginServer.Start("127.0.0.1:0", nullptr));
    PluginManagerOptions options;
    options.health.probeInterval = std::chrono::seconds(60);
    PluginManager manager(options);
    ASSERT_TRUE(manager.OpenRuntimeStore(":memory:"));
    ASSERT_TRUE(manager.Start());
    ASSERT_TRUE(manager.Start());
    auto request = MakeRegistrationRequest(pluginServer.listen_address().port);
    dcp::worker::v1::RegisterPluginResponse registerResponse;

    manager.RegistrationService().RegisterPlugin(nullptr, &request, &registerResponse, nullptr);

    ASSERT_EQ(dcp::v1::OPERATION_CODE_OK, registerResponse.status().code());
    const PluginCalculationResult invocation = manager.Calculate("host/1001", R"({"value":7})");
    EXPECT_EQ(PluginInvocationStatus::kSucceeded, invocation.status);
    google::protobuf::Struct invocationResult;
    ASSERT_TRUE(ParseJsonToStruct(invocation.resultJson, &invocationResult));
    EXPECT_EQ(R"({"value":7})", invocationResult.fields().at("payload").string_value());
    const WorkerPluginProjection projection = manager.CaptureProjection();
    ASSERT_EQ(1U, projection.plugins.size());
    EXPECT_EQ("host/1001", projection.plugins.front().route_key());

    manager.Stop();
    manager.Stop();
    EXPECT_FALSE(manager.HasPlugin("host/1001"));
    pluginServer.Stop(0);
    pluginServer.Join();
}

TEST(PluginManagerTest, ClearInstanceRemovedCallbackWaitsForInFlightCallback)
{
    ManagerTestPluginService pluginService;
    brpc::Server pluginServer;
    ASSERT_EQ(0, pluginServer.AddService(&pluginService, brpc::SERVER_DOESNT_OWN_SERVICE));
    ASSERT_EQ(0, pluginServer.Start("127.0.0.1:0", nullptr));
    PluginManager manager;
    auto request = MakeRegistrationRequest(pluginServer.listen_address().port);
    dcp::worker::v1::RegisterPluginResponse registerResponse;
    manager.RegistrationService().RegisterPlugin(nullptr, &request, &registerResponse, nullptr);
    ASSERT_EQ(dcp::v1::OPERATION_CODE_OK, registerResponse.status().code());

    std::mutex callbackMutex;
    std::condition_variable callbackCondition;
    bool callbackEntered = false;
    bool releaseCallback = false;
    manager.SetInstanceRemovedCallback([&](const PluginRemovedEvent&) {
        std::unique_lock<std::mutex> lock(callbackMutex);
        callbackEntered = true;
        callbackCondition.notify_all();
        callbackCondition.wait(lock, [&]() { return releaseCallback; });
    });
    std::thread evictionThread([&]() { manager.Evict(request.route_key(), request.instance_id(), "测试同步注销"); });
    {
        std::unique_lock<std::mutex> lock(callbackMutex);
        callbackCondition.wait(lock, [&]() { return callbackEntered; });
    }

    std::atomic<bool> clearReturned{false};
    std::thread clearThread([&]() {
        manager.ClearInstanceRemovedCallbackAndWait();
        clearReturned.store(true, std::memory_order_release);
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    EXPECT_FALSE(clearReturned.load(std::memory_order_acquire));
    {
        std::lock_guard<std::mutex> lock(callbackMutex);
        releaseCallback = true;
    }
    callbackCondition.notify_all();
    evictionThread.join();
    clearThread.join();
    EXPECT_TRUE(clearReturned.load(std::memory_order_acquire));

    pluginServer.Stop(0);
    pluginServer.Join();
}

}  // namespace
}  // namespace dcp
