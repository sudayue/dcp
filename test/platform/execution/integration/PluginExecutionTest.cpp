/** @file PluginExecutionTest.cpp
 * @brief 真实 Worker 与通用插件运行组件的 v3 跨 RPC 消费测试。
 */
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>

#include <brpc/channel.h>
#include <brpc/controller.h>
#include <brpc/server.h>
#include <gtest/gtest.h>

#include "execution/NodeExecutionRpc.h"
#include "execution/NodeExecutionService.h"
#include "execution/PluginClient.h"
#include "execution/PluginRegistrationRpc.h"
#include "infra/identity/Uuid.h"
#include "plugins/framework/application/PluginHostApp.h"
#include "plugins/framework/registration/PluginRegistrationClient.h"
#include "support/PortUtils.h"
#include "transport/ExecutionV5Codec.h"

namespace dcp {
using dcp::execution_contract::ExecutionSuccess;
namespace {
using execution_contract::ExecutionCode;
using execution_contract::ExecutionInvocation;
using execution_contract::ExecutionOutcome;
using execution_contract::PayloadEncoding;

class ByteExecutor final : public plugin::PluginExecutor
{
public:
    explicit ByteExecutor(PluginDescriptor descriptor)
        : m_descriptor(std::move(descriptor))
    {
    }

    ExecutionOutcome Execute(const execution_contract::ExecutionRequest& request, const plugin::PluginExecutionContext&)
        override
    {
        ++calls;
        std::unique_lock<std::mutex> lock(m_mutex);
        m_condition.wait(lock, [this] { return !m_blocked; });
        if (wrongReceipt.load()) {
            return ExecutionOutcome::Succeeded(
                {"test.output", 1, PayloadEncoding::kProtobuf, request.input.InlineData()}, {},
                execution_contract::ExecutionReceipt{
                    {m_descriptor.pluginId, m_descriptor.version, m_descriptor.packageDigest},
                    request.operation,
                    GenerateUuidV4()
                }
            );
        }
        return ExecutionOutcome::Succeeded(request.input.InlineData());
    }

    void Block()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_blocked = true;
    }

    void Release()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_blocked = false;
        m_condition.notify_all();
    }

    std::atomic<int> calls{0};
    std::atomic<bool> wrongReceipt{false};

private:
    PluginDescriptor m_descriptor;
    std::mutex m_mutex;
    std::condition_variable m_condition;
    bool m_blocked = false;
};

template <typename TPredicate>
bool WaitUntil(TPredicate predicate)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (std::chrono::steady_clock::now() < deadline) {
        if (predicate()) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return predicate();
}

class PluginExecutionTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_descriptor.pluginId = "test.echo";
        m_descriptor.displayName = "字节测试插件";
        m_descriptor.version = "1.0";
        m_descriptor.packageDigest.assign(64, 'a');
        m_descriptor.operations = {
            {"echo.copy", {"test.input", 1, PayloadEncoding::kProtobuf}, {"test.output", 1, PayloadEncoding::kProtobuf}}
        };
        m_descriptor.limits.maxQueued = 0;
        m_descriptor.limits.maxQueuedBytes = 0;
        m_descriptor.limits.maxInputBytes = 1024;
        m_descriptor.limits.maxResultBytes = 1024;
        m_workerId = GenerateUuidV4();
        m_directory = std::make_unique<PluginDirectory>(PluginDirectoryOptions{std::chrono::milliseconds(60), {}});
        m_client = std::make_unique<PluginClient>();
        PluginServiceOptions options;
        options.expirySweepInterval = std::chrono::milliseconds(10);
        options.removedCallback = [this](const node_execution::PluginRemoved& removed) {
            m_client->RemoveChannel({removed.instance.instanceId, removed.instance.rpcEndpoint});
        };
        m_plugins = std::make_unique<PluginService>(
            std::move(options), *m_directory,
            [this](
                node_execution::PluginTarget target, ExecutionInvocation invocation, node_execution::TimePoint deadline,
                execution_contract::ExecutionDone done
            ) { m_client->ExecuteAsync(std::move(target), std::move(invocation), deadline, std::move(done)); }
        );
        m_registration = std::make_unique<PluginRegistrationRpc>(*m_plugins, [this](const std::string& endpoint) {
            return m_client->Probe(endpoint);
        });
        m_tasks = std::make_unique<NodeExecutionService>(NodeExecutionOptions{2}, *m_plugins);
        m_rpc = std::make_unique<NodeExecutionRpc>(*m_tasks, m_workerId, 4096);
        ASSERT_TRUE(m_plugins->Start());
        ASSERT_TRUE(m_tasks->Start());
        ASSERT_EQ(m_server.AddService(m_registration.get(), brpc::SERVER_DOESNT_OWN_SERVICE), 0);
        ASSERT_EQ(m_server.AddService(m_rpc.get(), brpc::SERVER_DOESNT_OWN_SERVICE), 0);
        ASSERT_EQ(m_server.Start("127.0.0.1:0", nullptr), 0);
        m_platformEndpoint = "127.0.0.1:" + std::to_string(m_server.listen_address().port);
        brpc::ChannelOptions channelOptions;
        channelOptions.max_retry = 0;
        channelOptions.timeout_ms = 1000;
        ASSERT_EQ(m_channel.Init(m_platformEndpoint.c_str(), &channelOptions), 0);
        m_rpc->SetReady(true);
        const auto port = test::AllocateAvailablePort();
        ASSERT_GT(port, 0);
        plugin::PluginProcessOptions process;
        process.listenEndpoint = "127.0.0.1:" + std::to_string(port);
        process.advertiseEndpoint = process.listenEndpoint;
        process.platformEndpoint = m_platformEndpoint;
        process.instanceName = "echo-node";
        process.heartbeatInterval = std::chrono::milliseconds(15);
        process.executionTimeout = std::chrono::milliseconds::zero();
        m_pluginEndpoint = process.listenEndpoint;
        m_app = std::make_unique<plugin::PluginHostApp>(std::move(process), [this](std::string&) {
            auto executor = std::make_unique<ByteExecutor>(m_descriptor);
            m_observer = executor.get();
            return plugin::LoadedPlugin{m_descriptor, std::move(executor)};
        });
        std::string error;
        ASSERT_TRUE(m_app->Start(error)) << error;
        ASSERT_TRUE(WaitUntil([this] { return m_directory->Count() == 1; }));
        const auto status = m_app->Status();
        ASSERT_TRUE(status);
        if (status) {
            m_pluginId = status->instanceId;
        }
    }

    void TearDown() override
    {
        if (m_observer) {
            m_observer->Release();
        }
        if (m_app) {
            EXPECT_TRUE(m_app->Stop());
            m_app.reset();
        }
        if (m_rpc) {
            m_rpc->SetReady(false);
        }
        if (m_tasks) {
            m_tasks->Close();
        }
        m_server.Stop(0);
        if (m_tasks) {
            m_tasks->Stop();
        }
        m_server.Join();
        if (m_plugins) {
            m_plugins->Stop();
        }
    }

    ExecutionInvocation Invocation(std::string input) const
    {
        ExecutionInvocation invocation;
        invocation.target = {m_descriptor.pluginId, m_descriptor.version, m_descriptor.packageDigest};
        invocation.request = {
            "test.request-1", "echo.copy", {"test.input", 1, PayloadEncoding::kProtobuf, std::move(input)}
        };
        invocation.maxResultBytes = 1024;
        invocation.remainingTimeoutMs = 500;
        return invocation;
    }

    ExecutionOutcome Execute(const ExecutionInvocation& invocation, std::string workerId = {})
    {
        execution::v5::ExecuteRequest request;
        auto pinned = invocation;
        pinned.expectedPluginInstanceId = m_pluginId;
        protocol::v5::WriteInvocation(std::move(pinned), workerId.empty() ? m_workerId : workerId, &request);
        execution::v5::ExecuteResponse response;
        brpc::Controller controller;
        node::v5::NodeExecutionService_Stub stub(&m_channel);
        stub.Execute(&controller, &request, &response, nullptr);
        EXPECT_FALSE(controller.Failed()) << controller.ErrorText();
        return protocol::v5::ReadOutcome(
            std::move(response), invocation.request.requestId, execution_contract::MakePluginSelection(invocation),
            {"test.output", 1, PayloadEncoding::kProtobuf}, invocation.maxResultBytes
        );
    }

    PluginDescriptor m_descriptor;
    std::string m_workerId;
    std::string m_pluginId;
    std::string m_platformEndpoint;
    std::string m_pluginEndpoint;
    std::unique_ptr<PluginDirectory> m_directory;
    std::unique_ptr<PluginClient> m_client;
    std::unique_ptr<PluginService> m_plugins;
    std::unique_ptr<PluginRegistrationRpc> m_registration;
    std::unique_ptr<NodeExecutionService> m_tasks;
    std::unique_ptr<NodeExecutionRpc> m_rpc;
    brpc::Server m_server;
    brpc::Channel m_channel;
    std::unique_ptr<plugin::PluginHostApp> m_app;
    ByteExecutor* m_observer = nullptr;
};

TEST_F(PluginExecutionTest, OpaqueBinarySurvivesBothRpcHopsAndReportsActualAlgorithmInstance)
{
    const auto bytes = std::string("A\0\xffZ", 4);
    const auto outcome = Execute(Invocation(bytes));
    ASSERT_TRUE(outcome.IsSucceeded()) << outcome.message;
    EXPECT_EQ(std::get<ExecutionSuccess>(outcome.value).result.InlineData(), bytes);
    const auto& receipt = std::get<ExecutionSuccess>(outcome.value).receipt;
    ASSERT_TRUE(receipt);
    if (receipt) {
        EXPECT_EQ(receipt->pluginInstanceId, m_pluginId);
        EXPECT_NE(receipt->pluginInstanceId, m_workerId);
    }
    EXPECT_EQ(m_observer->calls.load(), 1);
    EXPECT_TRUE(WaitUntil([this] { return m_tasks->ActiveTaskCount() == 0; }));
}

TEST_F(PluginExecutionTest, RegistrationAndHeartbeatUseCompleteVerifiedDescription)
{
    std::this_thread::sleep_for(std::chrono::milliseconds(90));
    const auto instance = m_directory->Find(m_pluginId);
    ASSERT_TRUE(instance);
    if (instance) {
        EXPECT_EQ(instance->descriptor, m_descriptor);
        EXPECT_EQ(instance->instanceName, "echo-node");
    }
    PluginRegistrationClient client({m_platformEndpoint, 500});
    auto forged = m_descriptor;
    forged.operations.front().output.version = 2;
    EXPECT_FALSE(client.RegisterPlugin(forged, m_pluginEndpoint, m_pluginId, "echo-node").accepted);
    EXPECT_EQ(m_directory->Count(), 1U);
}

TEST_F(PluginExecutionTest, ExactTargetAndInputBudgetsRejectBeforeAlgorithmExecution)
{
    auto invocation = Invocation("{}");
    invocation.target.packageDigest.assign(64, 'b');
    EXPECT_EQ(Execute(invocation).Code(), ExecutionCode::kNotFound);
    invocation = Invocation("{}");
    invocation.request.operation = "echo.other";
    EXPECT_EQ(Execute(invocation).Code(), ExecutionCode::kNotFound);
    invocation = Invocation("{}");
    invocation.request.input.SetInlineSchema(
        {invocation.request.input.SchemaId(), 2, invocation.request.input.Encoding()}
    );
    EXPECT_EQ(Execute(invocation).Code(), ExecutionCode::kNotFound);
    invocation = Invocation(std::string(1025, 'x'));
    EXPECT_EQ(Execute(invocation).Code(), ExecutionCode::kNotFound);
    EXPECT_EQ(m_observer->calls.load(), 0);
}

TEST_F(PluginExecutionTest, StaleWorkerInstanceAndClosedAdmissionNeverExecute)
{
    EXPECT_EQ(Execute(Invocation("{}"), GenerateUuidV4()).Code(), ExecutionCode::kInstanceMismatch);
    m_rpc->SetReady(false);
    EXPECT_EQ(Execute(Invocation("{}")).Code(), ExecutionCode::kUnavailable);
    EXPECT_EQ(m_observer->calls.load(), 0);
}

TEST_F(PluginExecutionTest, CallerTimeoutPreservesUncertaintyAndActualPluginSlot)
{
    m_observer->Block();
    auto invocation = Invocation("{}");
    invocation.remainingTimeoutMs = 40;
    const auto outcome = Execute(invocation);
    EXPECT_EQ(outcome.Code(), ExecutionCode::kTimeout);
    EXPECT_TRUE(outcome.ExecutionMayContinue());
    EXPECT_EQ(Execute(Invocation("{}")).Code(), ExecutionCode::kUnavailable);
    EXPECT_EQ(m_observer->calls.load(), 1);
    m_observer->Release();
    EXPECT_TRUE(WaitUntil([this] { return m_tasks->ActiveTaskCount() == 0; }));
}

TEST_F(PluginExecutionTest, ForgedSuccessfulActualInstanceIsRejected)
{
    m_observer->wrongReceipt.store(true);
    const auto outcome = Execute(Invocation("{}"));
    EXPECT_EQ(outcome.Code(), ExecutionCode::kUnavailable);
    EXPECT_TRUE(outcome.ExecutionMayContinue());
    EXPECT_FALSE(outcome.IsSucceeded());
    EXPECT_EQ(m_observer->calls.load(), 1);
}

TEST_F(PluginExecutionTest, OldFailureAndHeartbeatCannotAffectRestartedInstanceAtSameEndpoint)
{
    auto target = m_directory->Reserve(execution_contract::MakePluginSelection(Invocation("{}")), 2, 1024);
    ASSERT_TRUE(target);
    if (!target) {
        return;
    }
    const auto oldInstance = m_pluginId;
    ASSERT_TRUE(m_app->Stop());
    m_observer = nullptr;
    std::string error;
    ASSERT_TRUE(m_app->Start(error)) << error;
    const auto status = m_app->Status();
    ASSERT_TRUE(status);
    if (!status) {
        return;
    }
    m_pluginId = status->instanceId;
    EXPECT_NE(m_pluginId, oldInstance);
    PluginRegistrationClient registration({m_platformEndpoint, 500});
    EXPECT_FALSE(registration.PluginHeartbeat(m_pluginEndpoint, oldInstance).accepted);
    auto promise = std::make_shared<std::promise<ExecutionOutcome>>();
    auto future = promise->get_future();
    m_plugins->ExecuteAsync(
        target->Target(), Invocation("{}"), node_execution::TimePoint::clock::now() + std::chrono::seconds(1),
        [promise](ExecutionOutcome outcome) { promise->set_value(std::move(outcome)); }
    );
    ASSERT_EQ(future.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    EXPECT_EQ(future.get().Code(), ExecutionCode::kUnavailable);
    EXPECT_TRUE(m_directory->Find(m_pluginId));
    EXPECT_TRUE(Execute(Invocation("{}")).IsSucceeded());
}

TEST_F(PluginExecutionTest, ExpiredBeforeDispatchDoesNotReachAlgorithm)
{
    auto target = m_directory->Reserve(execution_contract::MakePluginSelection(Invocation("{}")), 2, 1024);
    ASSERT_TRUE(target);
    if (!target) {
        return;
    }
    auto promise = std::make_shared<std::promise<ExecutionOutcome>>();
    auto future = promise->get_future();
    m_client->ExecuteAsync(
        target->Target(), Invocation("{}"), node_execution::TimePoint::clock::now(),
        [promise](ExecutionOutcome outcome) { promise->set_value(std::move(outcome)); }
    );
    ASSERT_EQ(future.wait_for(std::chrono::seconds(1)), std::future_status::ready);
    const auto outcome = future.get();
    EXPECT_EQ(outcome.Code(), ExecutionCode::kTimeout);
    EXPECT_FALSE(outcome.ExecutionMayContinue());
    EXPECT_EQ(m_observer->calls.load(), 0);
}

}  // namespace
}  // namespace dcp
