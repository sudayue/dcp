#include "execution/ExecutionControlClient.h"
#include "execution/PluginInvocationRpc.h"
#include "support/PluginCapabilitiesTestSupport.h"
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
#include "platform/node/PluginPublication.h"
#include "plugins/framework/application/PluginHostApp.h"
#include "plugins/framework/registration/PluginRegistrationClient.h"
#include "support/InvocationTestSupport.h"
#include "support/PortUtils.h"
#include "transport/ExecutionV6Codec.h"

namespace dcp {
using dcp::execution_contract::ExecutionSuccess;
namespace {
using execution_contract::BoundExecution;
using execution_contract::ExecutionCode;
using execution_contract::ExecutionOutcome;
using execution_contract::PayloadEncoding;

class ByteExecutor final : public plugin::PluginExecutor
{
public:
    explicit ByteExecutor(PluginPublication descriptor)
        : m_descriptor(std::move(descriptor))
    {
    }

    dcp::plugin::ExecutorOutcome
    Execute(const execution_contract::ExecutionRequest& request, const plugin::PluginExecutionContext&) override
    {
        ++calls;
        std::unique_lock<std::mutex> lock(m_mutex);
        m_condition.wait(lock, [this] { return !m_blocked; });
        if (wrongOutputSchema.load()) {
            return dcp::plugin::ExecutorOutcome::Succeeded(
                {"wrong.output", 1, PayloadEncoding::kProtobuf, request.input.InlineData()}
            );
        }
        return dcp::plugin::ExecutorOutcome::Succeeded(request.input.InlineData());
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
    std::atomic<bool> wrongOutputSchema{false};

private:
    PluginPublication m_descriptor;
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
        m_descriptor.release.pluginId = "test.echo";
        m_descriptor.metadata.displayName = "字节测试插件";
        m_descriptor.release.version = "1.0";
        m_descriptor.release.packageDigest.assign(64, 'a');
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
                node_execution::PluginTarget target, BoundExecution invocation, node_execution::TimePoint deadline,
                execution_contract::ExecutionDone done
            ) { m_client->ExecuteAsync(std::move(target), std::move(invocation), deadline, std::move(done)); }
        );
        m_registration = std::make_unique<PluginRegistrationRpc>(*m_plugins, [this](const std::string& endpoint) {
            return m_client->Probe(endpoint);
        });
        m_tasks = std::make_unique<NodeExecutionService>(NodeExecutionOptions{2}, *m_plugins);
        m_tasks->ConfigureTasks(
            m_workerId, [this] { return m_controlId; },
            [](execution_contract::ExecutionAuthorization&) -> std::optional<ExecutionOutcome> { return std::nullopt; }
        );
        m_tasks->ConfigureLifecycle(
            [](const node_execution::RuntimeToken& token, const std::string& taskId) {
                return ExecutionControlClient(token.rpcEndpoint, ExecutionControlDestination::kPlugin)
                    .Query(taskId, token.instanceId);
            },
            [](const node_execution::RuntimeToken& token, const std::string& taskId, ExecutionCode reason) {
                return ExecutionControlClient(token.rpcEndpoint, ExecutionControlDestination::kPlugin)
                    .Cancel(taskId, reason, token.instanceId);
            },
            [](const execution_contract::ExecutionState&, const std::string&) { return true; }
        );
        m_invocationRpc = std::make_unique<PluginInvocationRpc>(
            *m_tasks, m_workerId,
            [](execution_contract::ChildInvocation, node_execution::TimePoint, execution_contract::ExecutionDone done) {
                done(ExecutionOutcome::Rejected(ExecutionCode::kInvalidArgument, "此夹具没有工作流子入口"));
            },
            4096
        );
        m_rpc = std::make_unique<NodeExecutionRpc>(*m_tasks, m_workerId, 4096);
        ASSERT_TRUE(m_plugins->Start());
        ASSERT_TRUE(m_tasks->Start());
        ASSERT_EQ(m_server.AddService(m_registration.get(), brpc::SERVER_DOESNT_OWN_SERVICE), 0);
        ASSERT_EQ(m_server.AddService(m_rpc.get(), brpc::SERVER_DOESNT_OWN_SERVICE), 0);
        ASSERT_EQ(m_server.AddService(m_invocationRpc.get(), brpc::SERVER_DOESNT_OWN_SERVICE), 0);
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
            return plugin::LoadedPlugin{test::Definition(m_descriptor), std::move(executor)};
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

    BoundExecution Invocation(std::string input) const
    {
        BoundExecution invocation;
        invocation.target = {
            m_descriptor.release.pluginId, m_descriptor.release.version, m_descriptor.release.packageDigest
        };
        invocation.request = {
            "test.request-1", "echo.copy", {"test.input", 1, PayloadEncoding::kProtobuf, std::move(input)}
        };
        invocation.maxResultBytes = 1024;
        invocation.remainingTimeoutMs = 500;
        const auto root = GenerateUuidV4();
        invocation.binding = {root, root, m_controlId, m_workerId, m_pluginId};
        return invocation;
    }

    ExecutionOutcome Execute(const BoundExecution& invocation, std::string workerId = {})
    {
        execution::v6::ExecuteRequest request;
        auto pinned = dcp::test::CloneInvocation(invocation);
        pinned.binding.pluginInstanceId = m_pluginId;
        protocol::v6::WriteInvocation(std::move(pinned), workerId.empty() ? m_workerId : workerId, &request);
        execution::v6::ExecuteResponse response;
        brpc::Controller controller;
        node::v6::NodeExecutionService_Stub stub(&m_channel);
        stub.Execute(&controller, &request, &response, nullptr);
        EXPECT_FALSE(controller.Failed()) << controller.ErrorText();
        return protocol::v6::ReadOutcome(
            std::move(response), invocation.request.requestId, execution_contract::MakePluginSelection(invocation),
            {"test.output", 1, PayloadEncoding::kProtobuf}, invocation.maxResultBytes
        );
    }

    PluginPublication m_descriptor;
    std::string m_controlId = GenerateUuidV4();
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
    std::unique_ptr<PluginInvocationRpc> m_invocationRpc;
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
    ASSERT_FALSE(receipt.pluginInstanceId.empty());
    if (!receipt.pluginInstanceId.empty()) {
        EXPECT_EQ(receipt.pluginInstanceId, m_pluginId);
        EXPECT_NE(receipt.pluginInstanceId, m_workerId);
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
    EXPECT_FALSE(client
                     .RegisterPlugin(
                         test::Definition(forged), m_pluginEndpoint, m_pluginId, "echo-node",
                         dcp::test::EnabledCapabilities(forged)
                     )
                     .accepted);
    EXPECT_EQ(m_directory->Count(), 1U);
}

TEST_F(PluginExecutionTest, ExactTargetAndInputBudgetsRejectBeforeAlgorithmExecution)
{
    auto invocation = Invocation("{}");
    invocation.target.packageDigest.assign(64, 'b');
    EXPECT_EQ(Execute(dcp::test::CloneInvocation(invocation)).Code(), ExecutionCode::kNotFound);
    invocation = Invocation("{}");
    invocation.request.operation = "echo.other";
    EXPECT_EQ(Execute(dcp::test::CloneInvocation(invocation)).Code(), ExecutionCode::kNotFound);
    invocation = Invocation("{}");
    invocation.request.input.SetInlineSchema(
        {invocation.request.input.Schema().id, 2, invocation.request.input.Schema().encoding}
    );
    EXPECT_EQ(Execute(dcp::test::CloneInvocation(invocation)).Code(), ExecutionCode::kNotFound);
    invocation = Invocation(std::string(1025, 'x'));
    EXPECT_EQ(Execute(dcp::test::CloneInvocation(invocation)).Code(), ExecutionCode::kNotFound);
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
    const auto outcome = Execute(dcp::test::CloneInvocation(invocation));
    EXPECT_EQ(outcome.Code(), ExecutionCode::kTimeout);
    EXPECT_TRUE(outcome.ExecutionMayContinue());
    // 固定实例已被超时撤销路由；仍保留本地执行记录直到真实退出。
    EXPECT_EQ(Execute(Invocation("{}")).Code(), ExecutionCode::kNotFound);
    EXPECT_EQ(m_observer->calls.load(), 1);
    m_observer->Release();
    EXPECT_TRUE(WaitUntil([this] { return m_tasks->ActiveTaskCount() == 0; }));
}

TEST_F(PluginExecutionTest, WrongCandidateOutputSchemaIsRejected)
{
    m_observer->wrongOutputSchema.store(true);
    const auto outcome = Execute(Invocation("{}"));
    EXPECT_EQ(outcome.Code(), ExecutionCode::kInternal);
    EXPECT_FALSE(outcome.ExecutionMayContinue());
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
