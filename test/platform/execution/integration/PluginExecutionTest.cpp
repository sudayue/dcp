#include "execution/ExecutionControlClient.h"
#include "execution/PluginInvocationRpc.h"
#include "support/PluginRegistrationTestSupport.h"
#include "transport/TaskExecution.h"
/** @file PluginExecutionTest.cpp
 * @brief 真实执行节点与通用插件运行组件的 v13 消费测试。
 */
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>

#include <brpc/controller.h>
#include <brpc/server.h>
#include <gtest/gtest.h>

#include "contracts/PluginRegistration.h"
#include "execution/ExecutionPublication.h"
#include "execution/NodeExecutionRpc.h"
#include "execution/NodeExecutionService.h"
#include "execution/PluginRegistrationRpc.h"
#include "infra/identity/Uuid.h"
#include "plugins/framework/AbiTestFixture.h"
#include "plugins/framework/application/PluginHostApp.h"
#include "plugins/framework/execution/PluginInstanceConfiguration.h"
#include "plugins/framework/registration/PluginRegistrationClient.h"
#include "support/ExecutionFixture.h"
#include "support/InvocationTestSupport.h"
#include "support/PortUtils.h"
#include "support/ScopeExit.h"
#include "task/NodeExecutionClient.h"
#include "transport/ExecutionCodec.h"

namespace dcp {
using dcp::execution_contract::ExecutionSuccess;
namespace {
using dcp::BoundExecution;
using execution_contract::ExecutionCode;
using execution_contract::ExecutionOutcome;
using execution_contract::PayloadEncoding;

class BytePluginFixture final
{
public:
    int32_t Execute(const dcp_plugin_call& call, dcp_plugin_buffer& output)
    {
        ++calls;
        std::unique_lock<std::mutex> lock(m_mutex);
        m_condition.wait(lock, [this] { return !m_blocked; });
        return plugin::test_fixture::ReturnBytes(output, std::string(plugin::View(call.input)));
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

private:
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
        m_descriptor.publishedLimits = test::kTestPublishedLimits;
        m_descriptor.contract.release.pluginId = "test.echo";
        m_descriptor.displayName = "字节测试插件";
        m_descriptor.contract.release.version = "1.0";
        m_descriptor.contract.operations = {{"echo.copy", PayloadEncoding::kProtobuf, PayloadEncoding::kProtobuf}};
        m_descriptor.publishedLimits.maxQueuedTasks = 0;
        m_descriptor.publishedLimits.maxQueuedInputBytes = 0;
        m_descriptor.publishedLimits.maxInputBytes = 1024;
        m_descriptor.publishedLimits.maxResultBytes = 1024;
        m_workerId = GenerateUuidV4();
        m_directory = std::make_unique<PluginDirectory>(PluginDirectoryOptions{std::chrono::milliseconds(60), {}});
        m_filesDirectory = std::filesystem::temp_directory_path() / ("dcp-plugin-execution-" + GenerateUuidV4());
        storage::FileStoreOptions storage;
        storage.directory = m_filesDirectory / "source";
        storage.minFreeSize = 0;
        m_streams = std::make_unique<TaskStream>(TaskStreamOptions{std::make_shared<storage::FileStore>(storage)});
        PluginServiceOptions options;
        options.expirySweepInterval = std::chrono::milliseconds(10);
        m_plugins = std::make_unique<PluginService>(std::move(options), *m_directory);
        m_registration = std::make_unique<PluginRegistrationRpc>(*m_plugins);
        m_tasks = std::make_unique<NodeExecutionService>(NodeExecutionOptions{2}, *m_plugins);
        m_tasks->ConfigureTasks(
            m_workerId, [this] { return m_controlId; },
            [](const execution_contract::ExecutionAssignment&, auto&) -> std::optional<ExecutionOutcome> {
                return std::nullopt;
            }
        );
        m_tasks->ConfigureLifecycle(
            [](const node_execution::RuntimeToken& token, const std::string& taskId) {
                return ExecutionControlClient(token.rpcEndpoint).Query(taskId, token.instanceId);
            },
            [](const node_execution::RuntimeToken& token, const std::string& taskId, ExecutionCode reason) {
                return ExecutionControlClient(token.rpcEndpoint).Cancel(taskId, reason, token.instanceId);
            },
            [](const execution_contract::ExecutionState&, const std::string&) { return true; }
        );
        m_publication = std::make_unique<ExecutionPublication>(*m_tasks);
        m_rpc = std::make_unique<NodeExecutionRpc>(*m_tasks, *m_publication, m_workerId, 4096);
        m_invocationRpc = std::make_unique<PluginInvocationRpc>(
            *m_tasks, m_workerId, 4096, std::function<bool(const std::string&, const std::string&)>{},
            PluginInvocationRpc::PrepareChildStream{}
        );
        ASSERT_TRUE(m_plugins->Start());
        ASSERT_TRUE(m_tasks->Start());
        ASSERT_EQ(m_server.AddService(m_registration.get(), brpc::SERVER_DOESNT_OWN_SERVICE), 0);
        ASSERT_TRUE(m_rpc->RegisterServices(m_server));
        ASSERT_TRUE(m_invocationRpc->RegisterServices(m_server));
        ASSERT_EQ(m_server.Start("127.0.0.1:0", nullptr), 0);
        m_platformEndpoint = "127.0.0.1:" + std::to_string(m_server.listen_address().port);
        m_publication->SetReady(true);
        const auto port = test::AllocateAvailablePort();
        ASSERT_GT(port, 0);
        plugin::PluginProcessOptions process;

        process.endpoint = "127.0.0.1:" + std::to_string(port);
        process.platformEndpoint = m_platformEndpoint;
        process.instanceName = "echo-node";
        process.heartbeatInterval = std::chrono::milliseconds(15);
        process.executionTimeout = std::chrono::milliseconds::zero();
        process.payloadDirectory = m_filesDirectory / "plugin";
        m_pluginEndpoint = process.endpoint;
        m_app = std::make_unique<plugin::PluginHostApp>(std::move(process), [this](std::string&) {
            auto executor = std::make_shared<BytePluginFixture>();
            m_observer = executor.get();
            return plugin::test_fixture::MakeAbiPlugin(
                m_descriptor,
                [executor](const dcp_plugin_call& call, dcp_plugin_buffer& output) {
                    return executor->Execute(call, output);
                }
            );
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
            test::RequireTestDrain(m_app->Stop(), "插件执行夹具宿主");
            m_app.reset();
            m_observer = nullptr;
        }
        if (m_rpc) {
            m_publication->SetReady(false);
        }
        if (m_tasks) {
            m_tasks->Close();
        }
        if (m_rpc) {
            m_rpc->CloseStreams();
        }
        if (m_invocationRpc) {
            m_invocationRpc->CloseStreams();
        }
        if (m_streams) {
            m_streams->Close();
            test::RequireTestDrain(m_streams->WaitDrained(std::chrono::seconds(1)), "插件执行夹具来源流");
        }
        if (m_rpc) {
            test::RequireTestDrain(m_rpc->WaitStreamsDrained(std::chrono::seconds(1)), "插件执行夹具节点流");
        }
        if (m_invocationRpc) {
            test::RequireTestDrain(
                m_invocationRpc->WaitStreamsDrained(std::chrono::seconds(1)), "插件执行夹具子调用流"
            );
        }
        m_server.Stop(0);
        if (m_tasks) {
            test::RequireTestDrain(m_tasks->Stop(), "插件执行夹具本机账本");
        }
        m_server.Join();
        if (m_plugins) {
            m_plugins->Stop();
        }
        m_streams.reset();
        std::filesystem::remove_all(m_filesDirectory);
    }

    BoundExecution Invocation(std::string input) const
    {
        BoundExecution invocation;
        invocation.assignment.selection.release = {
            m_descriptor.contract.release.pluginId, m_descriptor.contract.release.version
        };
        invocation.assignment.requestId = "test.request-1";
        invocation.assignment.selectedOutputEncoding = m_descriptor.contract.operations.front().outputEncoding;
        invocation.assignment.selection.operation = "echo.copy";
        invocation.input = payload::Payload(std::move(input));

        invocation.deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
        const auto root = GenerateUuidV4();
        invocation.assignment.binding = {root, root, m_controlId, m_workerId, m_pluginId};
        return invocation;
    }

    ExecutionOutcome Execute(
        const BoundExecution& invocation, std::string workerId = {},
        std::optional<node_execution::TimePoint> suppliedDeadline = std::nullopt
    )
    {
        auto metadata = test::Assignment(invocation);

        if (!workerId.empty()) {
            metadata.binding.nodeInstanceId = workerId;
        }
        auto completed = std::make_shared<std::promise<TaskOutcome>>();
        auto ready = completed->get_future();
        const auto deadline = suppliedDeadline.value_or(invocation.deadline);
        m_nodeClient.ExecuteTaskAsync(
            {m_platformEndpoint, workerId.empty() ? m_workerId : workerId, m_descriptor.contract.release,
             test::EnableAllOperations(m_descriptor).enabledOperations.front(),
             invocation.assignment.binding.pluginInstanceId},
            BoundExecution{metadata, payload::Payload(test::PayloadBytes(invocation.input)), deadline}, *m_streams, {},
            [completed](TaskOutcome result) { completed->set_value(std::move(result)); }
        );
        if (ready.wait_for(std::chrono::seconds(2)) != std::future_status::ready) {
            return ExecutionOutcome::Failed(ExecutionCode::kTimeout, "正式发布结果未到达", {}, {}, true);
        }
        auto outcome = ready.get();
        if (!outcome.IsSucceeded()) {
            return {
                std::get<execution_contract::ExecutionFailure>(std::move(outcome.value)), std::move(outcome.message)
            };
        }
        auto& success = std::get<TaskSuccess>(outcome.value);
        auto body = std::move(success.result).TakeBytes(m_descriptor.publishedLimits.maxResultBytes);
        if (const auto* failure = std::get_if<storage::FileFailure>(&body)) {
            return ExecutionOutcome::Failed(ExecutionCode::kInternal, failure->message);
        }
        return ExecutionOutcome::Succeeded(
            success.resultEncoding, std::get<std::string>(std::move(body)), std::move(outcome.message),
            std::move(success.receipt)
        );
    }

    PluginAdvertisement m_descriptor;
    std::string m_controlId = GenerateUuidV4();
    std::string m_workerId;
    std::string m_pluginId;
    std::string m_platformEndpoint;
    std::string m_pluginEndpoint;
    std::unique_ptr<PluginDirectory> m_directory;
    std::unique_ptr<PluginService> m_plugins;
    std::unique_ptr<PluginRegistrationRpc> m_registration;
    std::unique_ptr<NodeExecutionService> m_tasks;
    std::unique_ptr<ExecutionPublication> m_publication;
    std::unique_ptr<NodeExecutionRpc> m_rpc;
    std::unique_ptr<PluginInvocationRpc> m_invocationRpc;
    brpc::Server m_server;
    std::unique_ptr<plugin::PluginHostApp> m_app;
    BytePluginFixture* m_observer = nullptr;
    NodeExecutionClient m_nodeClient;
    std::filesystem::path m_filesDirectory;
    std::unique_ptr<TaskStream> m_streams;
};

TEST_F(PluginExecutionTest, OpaqueBinarySurvivesBothRpcHopsAndReportsActualAlgorithmInstance)
{
    const auto bytes = std::string("A\0\xffZ", 4);
    const auto outcome = Execute(Invocation(bytes));
    ASSERT_TRUE(outcome.IsSucceeded()) << outcome.message;
    EXPECT_EQ(std::get<ExecutionSuccess>(outcome.value).resultData, bytes);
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
        // 操作预算和活动上限取自发布；独立的存活会话容量采用未覆盖的默认配置。
        auto expected = test::EnableAllOperations(m_descriptor);
        expected.maxLiveSessions = plugin::PluginRuntimeConfiguration{}.maxLiveSessions;
        EXPECT_EQ(instance->advertisement, expected);
        EXPECT_EQ(instance->instanceName, "echo-node");
    }
    const PluginRegistrationClientOptions client{m_platformEndpoint, 500};
    auto forged = m_descriptor;
    forged.contract.operations.front().outputEncoding = PayloadEncoding::kJson;
    forged.contract.operations.front().outputEncodings = {PayloadEncoding::kJson};
    EXPECT_FALSE(PreparePluginRegistration(
                     client, {m_pluginId, m_pluginEndpoint, "echo-node", dcp::test::EnableAllOperations(forged)}
    )
                     .registerPlugin()
                     .accepted);
    EXPECT_EQ(m_directory->Count(), 1U);
}

TEST_F(PluginExecutionTest, ExactTargetAndInputBudgetsRejectBeforeAlgorithmExecution)
{
    auto invocation = Invocation("{}");
    invocation.assignment.selection.release.version += "+other";
    EXPECT_EQ(Execute(dcp::test::CloneInvocation(invocation)).Code(), ExecutionCode::kNotFound);
    invocation = Invocation("{}");
    invocation.assignment.selection.operation = "echo.other";
    EXPECT_EQ(Execute(dcp::test::CloneInvocation(invocation)).Code(), ExecutionCode::kNotFound);
    invocation = Invocation(std::string(1025, 'x'));
    EXPECT_EQ(Execute(dcp::test::CloneInvocation(invocation)).Code(), ExecutionCode::kInvalidArgument);
    EXPECT_EQ(m_observer->calls.load(), 0);
}

TEST_F(PluginExecutionTest, StaleWorkerInstanceAndClosedAdmissionNeverExecute)
{
    EXPECT_EQ(Execute(Invocation("{}"), GenerateUuidV4()).Code(), ExecutionCode::kInstanceMismatch);
    m_publication->SetReady(false);
    EXPECT_EQ(Execute(Invocation("{}")).Code(), ExecutionCode::kUnavailable);
    EXPECT_EQ(m_observer->calls.load(), 0);
}

TEST_F(PluginExecutionTest, CallerTimeoutPreservesUncertaintyAndActualPluginSlot)
{
    m_observer->Block();
    auto invocation = Invocation("{}");
    invocation.deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(1000);
    auto running = std::async(std::launch::async, [&] { return Execute(invocation); });
    ASSERT_TRUE(WaitUntil([this] { return m_observer->calls.load() == 1; }));
    const auto outcome = running.get();
    EXPECT_EQ(outcome.Code(), ExecutionCode::kTimeout);
    EXPECT_TRUE(outcome.ExecutionMayContinue());
    // 通信尾部可先释放本机请求名额，实际算法仍持有精确插件的执行容量。
    const auto reserved = m_directory->Find(m_pluginId);
    if (!reserved) {
        FAIL() << "阻塞算法对应的插件实例缺失";
        return;
    }
    EXPECT_EQ(reserved->activeInvocations, 1U);
    EXPECT_EQ(m_observer->calls.load(), 1);
    m_observer->Release();
    EXPECT_TRUE(WaitUntil([this] { return m_tasks->ActiveTaskCount() == 0; }));
}

TEST_F(PluginExecutionTest, AcceptedExecutionKeepsTaskDeadlineAfterRpcWaitEnds)
{
    m_observer->Block();
    auto invocation = Invocation("{}");
    invocation.deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    NodeExecutionClient client({500, 200});
    auto completed = std::make_shared<std::promise<TaskOutcome>>();
    auto result = completed->get_future();
    client.ExecuteTaskAsync(
        {m_platformEndpoint, m_workerId, m_descriptor.contract.release,
         test::EnableAllOperations(m_descriptor).enabledOperations.front(), m_pluginId},
        std::move(invocation), *m_streams, {},
        [completed](TaskOutcome outcome) { completed->set_value(std::move(outcome)); }
    );
    ASSERT_TRUE(WaitUntil([this] { return m_observer->calls.load() == 1; }));
    EXPECT_EQ(result.wait_for(std::chrono::milliseconds(250)), std::future_status::timeout);
    m_observer->Release();
    ASSERT_EQ(result.wait_for(std::chrono::seconds(1)), std::future_status::ready);
    EXPECT_TRUE(result.get().IsSucceeded());
    EXPECT_EQ(m_observer->calls.load(), 1);
}

TEST_F(PluginExecutionTest, CandidateBytesUseDeclaredOperationOutputEncoding)
{
    const auto outcome = Execute(Invocation("{}"));
    ASSERT_TRUE(outcome.IsSucceeded()) << outcome.message;
    EXPECT_FALSE(outcome.ExecutionMayContinue());
    EXPECT_EQ(std::get<ExecutionSuccess>(outcome.value).resultEncoding, PayloadEncoding::kProtobuf);
    EXPECT_EQ(std::get<ExecutionSuccess>(outcome.value).resultData, "{}");
    EXPECT_EQ(m_observer->calls.load(), 1);
}

TEST_F(PluginExecutionTest, OldFailureAndHeartbeatCannotAffectRestartedInstanceAtSameEndpoint)
{
    auto target = m_directory->Reserve(
        dcp::PluginSelection{
            Invocation("{}").assignment.selection.release, Invocation("{}").assignment.selection.operation
        },
        2
    );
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
    const PluginRegistrationClientOptions registration{m_platformEndpoint, 500};
    EXPECT_FALSE(PreparePluginRegistration(
                     registration, {oldInstance, m_pluginEndpoint, "续租测试", test::EnableAllOperations(m_descriptor)}
    )
                     .heartbeat()
                     .accepted);
    auto stale = Invocation("{}");
    stale.assignment.binding.pluginInstanceId = oldInstance;
    const auto rejected = Execute(stale);
    EXPECT_EQ(rejected.Code(), ExecutionCode::kNotFound);
    EXPECT_TRUE(rejected.WasNotStarted());
    EXPECT_TRUE(m_directory->Find(m_pluginId));
    EXPECT_TRUE(Execute(Invocation("{}")).IsSucceeded());
}

TEST_F(PluginExecutionTest, ExpiredBeforeDispatchDoesNotReachAlgorithm)
{
    auto target = m_directory->Reserve(
        dcp::PluginSelection{
            Invocation("{}").assignment.selection.release, Invocation("{}").assignment.selection.operation
        },
        2
    );
    ASSERT_TRUE(target);
    if (!target) {
        return;
    }
    const auto outcome = Execute(Invocation("{}"), {}, node_execution::TimePoint::clock::now());
    EXPECT_EQ(outcome.Code(), ExecutionCode::kTimeout);
    EXPECT_FALSE(outcome.ExecutionMayContinue());
    EXPECT_EQ(m_observer->calls.load(), 0);
}
}  // namespace
}  // namespace dcp
