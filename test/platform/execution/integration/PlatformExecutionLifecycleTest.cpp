#include "support/PluginRegistrationTestSupport.h"
#include "transport/TaskExecution.h"
/**
 * @file PlatformExecutionLifecycleTest.cpp
 * @brief PlatformApp v3 生命周期事务测试
 */

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <brpc/channel.h>
#include <brpc/closure_guard.h>
#include <brpc/server.h>
#include <gtest/gtest.h>

#include "application/PlatformApp.h"
#include "contracts/PluginRegistration.h"
#include "dcp/ProtocolVersion.h"
#include "infra/identity/Uuid.h"
#include "infra/process/ProcessIdentity.h"
#include "node_control.pb.h"
#include "node_execution.pb.h"
#include "plugin_registration_service.pb.h"
#include "plugins/framework/application/PluginHostApp.h"
#include "plugins/framework/registration/PluginRegistrationClient.h"
#include "support/ExecutionResultTestSupport.h"
#include "support/InvocationTestSupport.h"
#include "support/PluginAdvertisementTestSupport.h"
#include "support/ScopeExit.h"
#include "task/NodeExecutionClient.h"
#include "task_control.pb.h"
#include "task_lifecycle.pb.h"
#include "transport/ExecutionCodec.h"

namespace dcp {
namespace {

bool WaitUntil(const std::function<bool()>& predicate, std::chrono::milliseconds timeout = std::chrono::seconds(5))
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

std::string FreeWorkerEndpoint()
{
    brpc::Server server;
    if (server.Start("127.0.0.1:0", nullptr) != 0) {
        return {};
    }
    const std::string endpoint = "127.0.0.1:" + std::to_string(server.listen_address().port);
    server.Stop(0);
    server.Join();
    return endpoint;
}

PluginAdvertisement MakeDescriptor(const std::string& displayName)
{
    PluginAdvertisement descriptor;
    descriptor.publishedLimits = {1, 64, 64 * 1024 * 1024, 16 * 1024 * 1024, 64 * 1024 * 1024};
    descriptor.contract.release.pluginId = "test.lifecycle";
    descriptor.displayName = displayName;
    descriptor.contract.release.version = "1.0";
    descriptor.contract.operations = {{"echo.copy", PayloadEncoding::kJson, PayloadEncoding::kJson}};
    descriptor.publishedLimits.maxInputBytes = 1024;
    descriptor.publishedLimits.maxResultBytes = 1024;
    return descriptor;
}

class FakeMasterControl final : public dcp::node::NodeControlService,
                                public dcp::task::TaskControlService,
                                public dcp::execution::ExecutionReportService
{
public:
    void RegisterWorker(
        google::protobuf::RpcController*, const dcp::node::RegisterWorkerRequest* request,
        dcp::node::RegisterWorkerResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard doneGuard(done);
        m_registerCount.fetch_add(1, std::memory_order_relaxed);
        {
            std::unique_lock<std::mutex> lock(m_mutex);
            m_lastEndpoint = request->endpoint();
            m_registerEntered = true;
            m_condition.notify_all();
            m_condition.wait(lock, [this]() { return !m_blockRegister || m_releaseRegister; });
        }

        response->set_success(m_acceptRegister.load(std::memory_order_acquire));
        response->set_protocol_version(protocol::kRpcVersion);
        response->set_control_instance_id("11111111-1111-4111-8111-111111111111");
        response->set_message(response->success() ? "ok" : "注册失败");
        if (response->success()) {
            m_knownToMaster.store(true, std::memory_order_release);
        }
    }

    void WorkerHeartbeat(
        google::protobuf::RpcController*, const dcp::node::WorkerHeartbeatRequest*,
        dcp::node::WorkerHeartbeatResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard doneGuard(done);

        response->set_registered(m_knownToMaster.load(std::memory_order_acquire));
    }

    void ReportPluginsChunk(
        google::protobuf::RpcController*, const dcp::node::ReportPluginsChunkRequest* request,
        dcp::node::ReportPluginsChunkResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard doneGuard(done);

        response->set_success(true);
        response->set_committed(request->finish());
    }

    void ConfirmTaskBinding(
        google::protobuf::RpcController*, const dcp::task::TaskAssignment* request,
        dcp::task::BoundTaskResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);

        response->set_remaining_timeout(request->remaining_timeout());
    }
    void ReportExecutionState(
        google::protobuf::RpcController*, const dcp::execution::ExecutionStateReport*,
        dcp::execution::ExecutionControlResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);

        response->set_accepted(true);
    }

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

    std::string LastEndpoint() const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_lastEndpoint;
    }

    std::atomic<bool> m_acceptRegister{true};
    std::atomic<bool> m_knownToMaster{false};
    std::atomic<int> m_registerCount{0};
    bool m_blockRegister = false;

private:
    mutable std::mutex m_mutex;
    std::condition_variable m_condition;
    bool m_registerEntered = false;
    bool m_releaseRegister = false;
    std::string m_lastEndpoint;
};

class PlatformExecutionLifecycleTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_directory = std::filesystem::temp_directory_path() / ("dcp-platform-lifecycle-" + GenerateUuidV4());
        brpc::ServiceOptions options;
        options.ownership = brpc::SERVER_DOESNT_OWN_SERVICE;
        ASSERT_EQ(0, m_masterServer.AddService(static_cast<dcp::node::NodeControlService*>(&m_master), options));
        ASSERT_EQ(0, m_masterServer.AddService(static_cast<dcp::task::TaskControlService*>(&m_master), options));
        ASSERT_EQ(
            0, m_masterServer.AddService(static_cast<dcp::execution::ExecutionReportService*>(&m_master), options)
        );
        ASSERT_EQ(0, m_masterServer.Start("127.0.0.1:0", nullptr));
    }

    void TearDown() override
    {
        m_master.ReleaseRegister();
        m_masterServer.Stop(0);
        m_masterServer.Join();
        std::filesystem::remove_all(m_directory);
    }

    PlatformOptions Options(const std::string& endpoint = "", const std::string& controlEndpoint = "") const
    {
        PlatformOptions options;
        options.memoryMaxBytes = 2ULL * 1024 * 1024 * 1024;
        options.managedMemoryBytes = 1024ULL * 1024 * 1024;
        options.role = PlatformRole::kExecution;
        options.controlEndpoint = controlEndpoint.empty()
                                      ? "127.0.0.1:" + std::to_string(m_masterServer.listen_address().port)
                                      : controlEndpoint;
        options.rpcEndpoint = endpoint.empty() ? FreeWorkerEndpoint() : endpoint;
        options.registration.heartbeatInterval = std::chrono::milliseconds(20);
        options.nodeControlRpc.rpcTimeout = 200;
        options.payloadDirectory = m_directory / "node-payload";
        options.projection.dbPath = m_directory / "node-runtime.db";
        return options;
    }

    void ExpectStageRollback(PlatformStartStage stage)
    {
        auto options = Options();
        options.failStartStage = [stage](PlatformStartStage current) { return current == stage; };
        PlatformApp app(options);
        EXPECT_FALSE(app.Start());
        EXPECT_FALSE(app.IsRunning());
        EXPECT_EQ(0, m_master.m_registerCount.load());
        EXPECT_FALSE(app.Start());
    }

    FakeMasterControl m_master;
    brpc::Server m_masterServer;
    std::filesystem::path m_directory;
};

struct ExecutionBarrier
{
    std::mutex mutex;
    std::condition_variable changed;
    bool entered = false;
    bool released = false;
    std::atomic<int> calls{0};
    bool WaitEntered()
    {
        std::unique_lock<std::mutex> lock(mutex);
        return changed.wait_for(lock, std::chrono::seconds(2), [this] { return entered; });
    }
    void Release()
    {
        std::lock_guard<std::mutex> lock(mutex);
        released = true;
        changed.notify_all();
    }
};

class LifecyclePlugin final : public plugin::Plugin
{
public:
    LifecyclePlugin(PluginAdvertisement publication, std::shared_ptr<ExecutionBarrier> barrier)
        : plugin::Plugin(publication.contract, publication.displayName, publication.publishedLimits)
        , m_barrier(std::move(barrier))
    {
    }
    plugin::ExecutorOutcome Execute(const plugin::ExecutionRequest& request, const plugin::PluginExecutionContext&)
        override
    {
        ++m_barrier->calls;
        std::unique_lock<std::mutex> lock(m_barrier->mutex);
        m_barrier->entered = true;
        m_barrier->changed.notify_all();
        m_barrier->changed.wait(lock, [this] { return m_barrier->released; });
        return plugin::ExecutorOutcome::Succeeded(request.Input());
    }

private:
    std::shared_ptr<ExecutionBarrier> m_barrier;
};

TaskOutcome PublishNative(
    NodeExecutionClient& client, TaskStream& streams, const PlatformOptions& options, const PlatformApp& app,
    const plugin::PluginHostStatus& plugin
)
{
    const auto id = GenerateUuidV4();
    dcp::BoundExecution invocation;
    invocation.assignment.selection.release = plugin.advertisement.contract.release;
    invocation.assignment.requestId = GenerateUuidV4();
    invocation.assignment.selection.operation = "echo.copy";
    invocation.input = payload::Payload("{}");

    invocation.assignment.binding = {
        id, id, "11111111-1111-4111-8111-111111111111", app.InstanceId(), plugin.instanceId
    };
    invocation.deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(5000);

    auto completed = std::make_shared<std::promise<TaskOutcome>>();
    auto ready = completed->get_future();
    client.ExecuteTaskAsync(
        {options.rpcEndpoint, app.InstanceId(), plugin.advertisement.contract.release,
         test::EnableAllOperations(plugin.advertisement).enabledOperations.front(), plugin.instanceId},
        std::move(invocation), streams, {},
        [completed](TaskOutcome outcome) { completed->set_value(std::move(outcome)); }
    );
    if (ready.wait_for(std::chrono::seconds(6)) != std::future_status::ready) {
        ADD_FAILURE() << "正式任务发布没有在通信期限后交付完成通知";
        return TaskOutcome::Failed(execution_contract::ExecutionCode::kTimeout, "测试等待正式发布超时");
    }
    return ready.get();
}

TEST_F(PlatformExecutionLifecycleTest, FullComputeCapacityKeepsControlPlaneAliveBeyondPluginTtl)
{
    auto options = Options();
    options.maxLiveSessions = 1;
    options.pluginHeartbeatTimeout = std::chrono::milliseconds(200);
    PlatformApp app(options);
    ASSERT_TRUE(app.Start());
    auto barrier = std::make_shared<ExecutionBarrier>();
    plugin::PluginProcessOptions process;
    process.memoryMaxBytes = 2ULL * 1024 * 1024 * 1024;
    process.managedMemoryBytes = 1024ULL * 1024 * 1024;
    process.listenEndpoint = FreeWorkerEndpoint();
    process.advertiseEndpoint = process.listenEndpoint;
    process.platformEndpoint = options.rpcEndpoint;
    process.instanceName = "满载测试插件";
    process.heartbeatInterval = std::chrono::milliseconds(20);
    process.executionTimeout = std::chrono::milliseconds::zero();
    process.maxQueued = 0;
    process.payloadDirectory = m_directory / "plugin-payload";
    plugin::PluginHostApp host(process, [barrier](std::string&) {
        return std::make_unique<LifecyclePlugin>(MakeDescriptor("满载测试插件"), barrier);
    });
    std::string error;
    ASSERT_TRUE(host.Start(error)) << error;
    const auto status = host.Status();
    if (!status) {
        FAIL() << "满载测试宿主未提供已启动实例";
        return;
    }
    const auto registeredPlugin = *status;
    storage::FileStoreOptions storage;
    storage.directory = m_directory / "source-payload";
    storage.minFreeSize = 0;
    TaskStream streams(TaskStreamOptions{std::make_shared<storage::FileStore>(storage)});
    NodeExecutionClient client;
    auto running =
        std::async(std::launch::async, [&] { return PublishNative(client, streams, options, app, registeredPlugin); });
    test::ScopeExit cleanup([&] {
        barrier->Release();
        streams.Close();
        if (running.valid()) {
            test::RequireTestDrain(
                running.wait_for(std::chrono::seconds(6)) == std::future_status::ready, "生命周期发布等待"
            );
        }
        test::RequireTestDrain(streams.WaitDrained(std::chrono::seconds(3)), "生命周期任务流");
        test::RequireTestDrain(host.Stop(), "生命周期插件宿主");
        test::RequireTestDrain(app.Stop(), "生命周期执行节点");
    });
    const bool entered = barrier->WaitEntered();
    EXPECT_TRUE(entered);
    brpc::Channel channel;
    brpc::ChannelOptions channelOptions;
    channelOptions.timeout_ms = 100;
    channelOptions.max_retry = 0;
    ASSERT_EQ(channel.Init(options.rpcEndpoint.c_str(), &channelOptions), 0);
    dcp::node::PluginRegistrationService_Stub registration(&channel);
    dcp::node::NodeExecutionService_Stub execution(&channel);
    if (entered) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(1200);
        do {
            brpc::Controller heartbeatController;
            dcp::common::PluginHeartbeatRequest heartbeat;

            heartbeat.set_endpoint(process.advertiseEndpoint);
            heartbeat.set_instance_id(registeredPlugin.instanceId);
            dcp::common::PluginHeartbeatResponse reply;
            registration.PluginHeartbeat(&heartbeatController, &heartbeat, &reply, nullptr);
            EXPECT_FALSE(heartbeatController.Failed());
            EXPECT_TRUE(reply.registered());
            brpc::Controller probeController;
            dcp::node::WorkerProbeRequest probe;
            probe.set_protocol_version(protocol::kRpcVersion);
            dcp::node::WorkerProbeResponse observed;
            execution.WorkerProbe(&probeController, &probe, &observed, nullptr);
            EXPECT_FALSE(probeController.Failed());
            EXPECT_EQ(observed.capacity(), 1U);
            EXPECT_EQ(running.wait_for(std::chrono::milliseconds(20)), std::future_status::timeout);
        } while (std::chrono::steady_clock::now() < deadline);
        const auto start = std::chrono::steady_clock::now();
        const auto rejected = PublishNative(client, streams, options, app, registeredPlugin);
        EXPECT_FALSE(rejected.IsSucceeded());
        EXPECT_TRUE(rejected.WasNotStarted()) << rejected.message;
        EXPECT_LT(std::chrono::steady_clock::now() - start, std::chrono::milliseconds(500));
        EXPECT_EQ(barrier->calls.load(), 1);
    }
    barrier->Release();
    EXPECT_TRUE(running.get().IsSucceeded());
    EXPECT_TRUE(host.Stop());
    streams.Close();
    EXPECT_TRUE(streams.WaitDrained(std::chrono::seconds(1)));
    EXPECT_TRUE(app.Stop());
}

TEST_F(PlatformExecutionLifecycleTest, WorkerReregistersAfterMasterRestartOnSameAddress)
{
    const int masterPort = []() {
        brpc::Server probe;
        EXPECT_EQ(0, probe.Start("127.0.0.1:0", nullptr));
        const int port = probe.listen_address().port;
        probe.Stop(0);
        probe.Join();
        return port;
    }();

    FakeMasterControl firstMaster;
    brpc::Server firstServer;
    brpc::ServiceOptions serviceOptions;
    serviceOptions.ownership = brpc::SERVER_DOESNT_OWN_SERVICE;
    ASSERT_EQ(0, firstServer.AddService(static_cast<dcp::node::NodeControlService*>(&firstMaster), serviceOptions));
    ASSERT_EQ(0, firstServer.Start(masterPort, nullptr));

    PlatformApp app(Options("", "127.0.0.1:" + std::to_string(masterPort)));
    ASSERT_TRUE(app.Start());
    ASSERT_TRUE(WaitUntil([&firstMaster]() { return firstMaster.m_registerCount.load() >= 1; }));

    // Master 在同一地址重启：心跳失败后自动回退到重新注册。
    firstServer.Stop(0);
    firstServer.Join();
    FakeMasterControl secondMaster;
    brpc::Server secondServer;
    ASSERT_EQ(0, secondServer.AddService(static_cast<dcp::node::NodeControlService*>(&secondMaster), serviceOptions));
    ASSERT_EQ(0, secondServer.Start(masterPort, nullptr));

    ASSERT_TRUE(WaitUntil([&secondMaster]() { return secondMaster.m_registerCount.load() >= 1; }));
    app.Stop();
    secondServer.Stop(0);
    secondServer.Join();
}

TEST_F(PlatformExecutionLifecycleTest, RegistrationFailureRollsBackServer)
{
    m_master.m_acceptRegister.store(false);
    PlatformApp app(Options());
    EXPECT_FALSE(app.Start());
    EXPECT_FALSE(app.IsRunning());
}

TEST_F(PlatformExecutionLifecycleTest, OccupiedEndpointFailsBeforeRegistration)
{
    brpc::Server occupied;
    ASSERT_EQ(0, occupied.Start("127.0.0.1:0", nullptr));
    PlatformApp app(Options("127.0.0.1:" + std::to_string(occupied.listen_address().port)));
    EXPECT_FALSE(app.Start());
    EXPECT_EQ(0, m_master.m_registerCount.load());
    occupied.Stop(0);
    occupied.Join();
}

TEST_F(PlatformExecutionLifecycleTest, StageFailuresRollbackCompletedWork)
{
    ExpectStageRollback(PlatformStartStage::kRegistration);
}

TEST_F(PlatformExecutionLifecycleTest, PluginExpiryStageFailureRollsBackSession)
{
    ExpectStageRollback(PlatformStartStage::kPluginDirectory);
}

TEST_F(PlatformExecutionLifecycleTest, TaskServiceStageFailureRollsBackSession)
{
    ExpectStageRollback(PlatformStartStage::kTaskService);
}

TEST_F(PlatformExecutionLifecycleTest, StopIsIdempotentAndWakesRunLoop)
{
    PlatformApp app(Options());
    ASSERT_TRUE(app.Start());
    std::thread runner([&app]() { app.RunUntilAskedToQuit(); });
    app.Stop();
    app.Stop();
    runner.join();
    EXPECT_FALSE(app.IsRunning());
}

TEST_F(PlatformExecutionLifecycleTest, ConcurrentStopHasSingleLifecycleOwner)
{
    PlatformApp app(Options());
    ASSERT_TRUE(app.Start());
    std::vector<std::thread> threads;
    for (int index = 0; index < 8; ++index) {
        threads.emplace_back([&app]() { app.Stop(); });
    }
    for (auto& thread : threads) {
        thread.join();
    }
    EXPECT_FALSE(app.IsRunning());
}

TEST_F(PlatformExecutionLifecycleTest, StopWaitsForRegistrationBeforeDrain)
{
    m_master.m_blockRegister = true;
    PlatformApp app(Options());
    auto starter = std::async(std::launch::async, [&] { return app.Start(); });
    test::ScopeExit startCleanup([&] {
        m_master.ReleaseRegister();
        if (starter.valid()) {
            test::RequireTestDrain(
                starter.wait_for(std::chrono::seconds(3)) == std::future_status::ready, "执行节点启动线程"
            );
        }
        test::RequireTestDrain(app.Stop(), "登记中断后的执行节点");
    });
    ASSERT_TRUE(m_master.WaitForRegister());
    auto stopper = std::async(std::launch::async, [&app] { return app.Stop(); });
    test::ScopeExit stopCleanup([&] {
        m_master.ReleaseRegister();
        if (stopper.valid()) {
            test::RequireTestDrain(
                stopper.wait_for(std::chrono::seconds(3)) == std::future_status::ready, "执行节点停止线程"
            );
        }
    });
    m_master.ReleaseRegister();
    ASSERT_EQ(starter.wait_for(std::chrono::seconds(3)), std::future_status::ready);
    ASSERT_EQ(stopper.wait_for(std::chrono::seconds(3)), std::future_status::ready);
    EXPECT_TRUE(starter.get());
    EXPECT_TRUE(stopper.get());
    EXPECT_FALSE(app.IsRunning());
}

TEST_F(PlatformExecutionLifecycleTest, RegistersConfiguredFixedEndpoint)
{
    const std::string endpoint = FreeWorkerEndpoint();
    PlatformApp app(Options(endpoint));
    ASSERT_TRUE(app.Start());
    EXPECT_EQ(endpoint, m_master.LastEndpoint());
    app.Stop();
}

TEST_F(PlatformExecutionLifecycleTest, RejectsDynamicOrWildcardEndpoint)
{
    EXPECT_THROW(PlatformApp dynamic(Options("127.0.0.1:0")), std::runtime_error);
    EXPECT_THROW(PlatformApp wildcard(Options("0.0.0.0:8720")), std::runtime_error);
    EXPECT_EQ(0, m_master.m_registerCount.load());
}

/**
 * @brief 生成合法 UUID v4 形式的 instanceId
 *
 * 注册入口要求 instance_id 为 36 位小写十六进制 UUID，且 version 位（下标 14）为 '4'、
 * variant 位（下标 19）为 '8'～'b'（见 common/Identity/Uuid.cpp），因此不能直接用序号拼接。
 */
TEST_F(PlatformExecutionLifecycleTest, DirectDeliveryAndRegistrationRemainBoundedAcrossInstanceChurn)
{
    auto options = Options();
    options.maxLiveSessions = 1;
    PlatformApp app(options);
    ASSERT_TRUE(app.Start());
    auto barrier = std::make_shared<ExecutionBarrier>();
    barrier->Release();
    plugin::PluginProcessOptions process;
    process.memoryMaxBytes = 2ULL * 1024 * 1024 * 1024;
    process.managedMemoryBytes = 1024ULL * 1024 * 1024;
    process.listenEndpoint = FreeWorkerEndpoint();
    process.advertiseEndpoint = process.listenEndpoint;
    process.platformEndpoint = options.rpcEndpoint;
    process.instanceName = "替换测试插件";
    process.heartbeatInterval = std::chrono::milliseconds(20);
    process.executionTimeout = std::chrono::milliseconds::zero();
    process.payloadDirectory = m_directory / "churn-plugin-payload";
    plugin::PluginHostApp host(process, [barrier](std::string&) {
        return std::make_unique<LifecyclePlugin>(MakeDescriptor("替换测试插件"), barrier);
    });
    storage::FileStoreOptions storage;
    storage.directory = m_directory / "churn-source-payload";
    storage.minFreeSize = 0;
    TaskStream streams(TaskStreamOptions{std::make_shared<storage::FileStore>(storage)});
    NodeExecutionClient client;
    std::set<std::string> instances;
    constexpr int kChurnRounds = 20;
    for (int round = 0; round < kChurnRounds; ++round) {
        std::string error;
        ASSERT_TRUE(host.Start(error)) << error;
        const auto status = host.Status();
        if (!status) {
            FAIL() << "换代测试宿主未提供已启动实例";
            return;
        }
        const auto registeredPlugin = *status;
        EXPECT_TRUE(instances.insert(registeredPlugin.instanceId).second);
        // 准确新实例登记的 ACK 包含旧实例移除通知；下一任务前必须已经淘汰旧代次通道。
        const PluginRegistrationClientOptions registration{options.rpcEndpoint, 1000};
        const auto operatingProcess = dcp::process::ReadCurrentProcessIdentity();
        const auto registered =
            PreparePluginRegistration(
                registration, {registeredPlugin.instanceId, process.advertiseEndpoint, registeredPlugin.instanceName,
                               registeredPlugin.advertisement, static_cast<std::uint32_t>(operatingProcess.pid),
                               operatingProcess.startTicks}
            )
                .registerPlugin();
        ASSERT_TRUE(registered.transportSucceeded) << registered.message;
        ASSERT_TRUE(registered.accepted) << registered.message;
        EXPECT_EQ(app.PluginChannelCount(), 0U);
        auto result = PublishNative(client, streams, options, app, registeredPlugin);
        ASSERT_TRUE(result.IsSucceeded()) << result.message;
        EXPECT_EQ(std::get<TaskSuccess>(result.value).receipt.pluginInstanceId, registeredPlugin.instanceId);
        ASSERT_TRUE(WaitUntil([&] { return app.ExecutionStates().empty(); }));
        // 监视可能已经查询当前合法实例；其短 RPC 通道继续复用，但不得保留任何旧代次。
        EXPECT_LE(app.PluginChannelCount(), 1U);
        EXPECT_LE(client.ChannelCount(), 1U);
        ASSERT_TRUE(host.Stop());
    }
    EXPECT_EQ(barrier->calls.load(), kChurnRounds);
    streams.Close();
    EXPECT_TRUE(streams.WaitDrained(std::chrono::seconds(1)));
    ASSERT_TRUE(app.Stop());
    EXPECT_EQ(app.PluginChannelCount(), 0U);
}

}  // namespace
}  // namespace dcp
