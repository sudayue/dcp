#include "infra/identity/Uuid.h"
#include "support/PluginAuthorizationTestNode.h"
#include "support/PluginCapabilitiesTestSupport.h"
#include "transport/TaskExecution.h"
/** @file PluginHostLifecycleTest.cpp
 * @brief 组合宿主的真实 RPC、容量覆盖、失败回滚与停止重入验证。
 */
#include <atomic>
#include <chrono>
#include <filesystem>
#include <functional>
#include <future>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <brpc/channel.h>
#include <brpc/closure_guard.h>
#include <brpc/controller.h>
#include <brpc/server.h>
#include <gtest/gtest.h>

#include "contracts/PluginContract.h"
#include "plugin_registration_service.pb.h"
#include "plugins/framework/application/PluginHostApp.h"
#include "support/InvocationTestSupport.h"
#include "task_lifecycle.pb.h"
#include "transport/ExecutionCodec.h"

namespace dcp::plugin {
using dcp::execution_contract::ExecutionSuccess;
namespace {
using execution_contract::ExecutionCode;
using execution_contract::ExecutionOutcome;
using execution_contract::PayloadEncoding;

std::string FreeEndpoint()
{
    brpc::Server reservation;
    EXPECT_EQ(reservation.Start("127.0.0.1:0", nullptr), 0);
    const auto endpoint = "127.0.0.1:" + std::to_string(reservation.listen_address().port);
    reservation.Stop(0);
    reservation.Join();
    return endpoint;
}

test::PluginAuthorizationTestNode& AuthorizationNode()
{
    static test::PluginAuthorizationTestNode node;
    return node;
}

PluginProcessOptions Options()
{
    PluginProcessOptions options;
    options.platformEndpoint = AuthorizationNode().Endpoint();
    options.listenEndpoint = FreeEndpoint();
    options.advertiseEndpoint = options.listenEndpoint;
    options.executionTimeout = std::chrono::milliseconds::zero();
    options.instanceName = "echo-instance";
    return options;
}

PluginDefinition Descriptor()
{
    PluginDefinition descriptor;
    descriptor.release.pluginId = "test.echo";
    descriptor.displayName = "回显插件";

    descriptor.release.version = "1.0";
    descriptor.operations = {{"echo.copy", PayloadEncoding::kProtobuf, PayloadEncoding::kProtobuf}};
    descriptor.limits = {1, 8, 8192, 1024, 1024};
    return descriptor;
}

struct ExecutionGate
{
    std::promise<void> entered;
    std::shared_future<void> release;
    std::function<void()> observeApp;
    std::atomic<int> destroyed{0};
};

class HostEchoExecutor final : public PluginExecutor
{
public:
    explicit HostEchoExecutor(std::shared_ptr<ExecutionGate> gate = {})
        : m_gate(std::move(gate))
    {
    }

    ~HostEchoExecutor() override
    {
        if (m_gate) {
            ++m_gate->destroyed;
        }
    }

    dcp::plugin::ExecutorOutcome Execute(const ExecutionRequest& request, const PluginExecutionContext&) override
    {
        if (m_gate) {
            m_gate->entered.set_value();
            m_gate->release.wait();
            if (m_gate->observeApp) {
                m_gate->observeApp();
            }
        }
        return dcp::plugin::ExecutorOutcome::Succeeded(request.inputData);
    }

private:
    std::shared_ptr<ExecutionGate> m_gate;
};

PluginLoader Loader(
    std::atomic<int>& loads, PluginDefinition descriptor = Descriptor(), std::shared_ptr<ExecutionGate> gate = {}
)
{
    return [&loads, descriptor = std::move(descriptor), gate = std::move(gate)](std::string&) {
        ++loads;
        return std::optional<LoadedPlugin>(LoadedPlugin{descriptor, std::make_unique<HostEchoExecutor>(gate)});
    };
}

ExecutionOutcome Invoke(const PluginProcessOptions& options, const PluginHostStatus& status)
{
    dcp::BoundExecution invocation;
    invocation.assignment.selection.release = {status.descriptor.release.pluginId, status.descriptor.release.version};
    invocation.assignment.requestId = "host-request";
    invocation.assignment.selection.operation = "echo.copy";
    invocation.input = payload::Payload("opaque");
    invocation.deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(1000);
    const auto rootId = GenerateUuidV4();
    invocation.assignment.binding = {rootId, rootId, GenerateUuidV4(), test::kAuthorizationNodeId, status.instanceId};
    EXPECT_EQ(options.platformEndpoint, AuthorizationNode().Endpoint());
    auto metadata = test::Assignment(invocation);

    const auto reports = AuthorizationNode().ReportCount();
    auto result = AuthorizationNode().Publish(metadata, test::PayloadBytes(invocation.input));
    if (result.wait_for(std::chrono::seconds(2)) != std::future_status::ready) {
        return ExecutionOutcome::Failed(ExecutionCode::kTimeout, "测试发布结果尚未完整到达", {}, {}, true);
    }
    auto outcome = result.get();
    if (!outcome.IsSucceeded()) {
        return {std::get<execution_contract::ExecutionFailure>(std::move(outcome.value)), std::move(outcome.message)};
    }
    EXPECT_TRUE(AuthorizationNode().WaitReported(reports));
    auto& success = std::get<TaskSuccess>(outcome.value);
    auto bytes = std::move(success.result).TakeBytes(status.policy.enabledOperations.front().maxResultSize);
    if (const auto* failure = std::get_if<storage::FileFailure>(&bytes)) {
        return ExecutionOutcome::Failed(ExecutionCode::kInternal, failure->message);
    }
    return ExecutionOutcome::Succeeded(
        success.resultEncoding, std::get<std::string>(std::move(bytes)), std::move(outcome.message),
        std::move(success.receipt)
    );
}

bool WaitUntil(const std::function<bool()>& predicate)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    while (!predicate() && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return predicate();
}

class UnusedWorkflow final : public PluginWorkflowExecutor
{
public:
    explicit UnusedWorkflow(std::atomic<int>& destroyed)
        : m_destroyed(destroyed)
    {
    }
    ~UnusedWorkflow() override { ++m_destroyed; }
    ExecutorOutcome ExecuteWorkflow(const ExecutionRequest&, const WorkflowContext&) override
    {
        ADD_FAILURE() << "未启用的 Workflow 不应进入执行机制";
        return ExecutorOutcome::Failed(ExecutionCode::kInternal, "未启用操作");
    }

private:
    std::atomic<int>& m_destroyed;
};

TEST(PluginHostLifecycleTest, DisabledLoadedWorkflowDoesNotChangeStandaloneComputeConfiguration)
{
    auto options = Options();
    options.platformEndpoint.clear();
    options.enabledOperations = {"echo.copy"};
    options.maxLiveSessions = 48;
    std::atomic<int> unusedDestroyed{0};
    PluginHostApp app(options, [&](std::string&) {
        auto definition = Descriptor();
        definition.operations.push_back(
            {"echo.workflow", PayloadEncoding::kProtobuf, PayloadEncoding::kProtobuf, PluginOperationKind::kWorkflow}
        );
        LoadedPlugin loaded{std::move(definition), std::make_unique<HostEchoExecutor>()};
        loaded.workflow = std::make_unique<UnusedWorkflow>(unusedDestroyed);
        return std::optional<LoadedPlugin>(std::move(loaded));
    });
    std::string error;
    ASSERT_TRUE(app.Start(error)) << error;
    ASSERT_TRUE(app.Status());
    EXPECT_EQ(app.Status()->policy.maxLiveSessions, 9U);
    EXPECT_EQ(app.Status()->policy.enabledOperations.size(), 1U);
    EXPECT_EQ(app.Status()->descriptor.operations.size(), 2U);
    EXPECT_EQ(unusedDestroyed.load(), 1);
    EXPECT_TRUE(app.WaitForReady(std::chrono::steady_clock::now() + std::chrono::seconds(1)));
    EXPECT_TRUE(app.Stop());
}

TEST(PluginHostLifecycleTest, RuntimeRpcCreatesNewInstanceOnRestart)
{
    auto options = Options();
    std::atomic<int> loads{0};
    PluginHostApp app(options, Loader(loads, Descriptor()));
    EXPECT_TRUE(app.Stop());
    std::string error = "旧错误";
    ASSERT_TRUE(app.Start(error)) << error;
    EXPECT_TRUE(error.empty());
    const auto first = app.Status();
    ASSERT_TRUE(first);
    if (!first) {
        return;
    }
    EXPECT_EQ(first->instanceName, options.instanceName);
    const auto result = Invoke(options, *first);
    EXPECT_TRUE(result.IsSucceeded()) << result.message;
    EXPECT_EQ(std::get<ExecutionSuccess>(result.value).resultData, "opaque");
    EXPECT_TRUE(app.Start(error));
    EXPECT_EQ(loads.load(), 1);
    EXPECT_TRUE(app.Stop());
    EXPECT_FALSE(app.Status());
    ASSERT_TRUE(app.Start(error)) << error;
    const auto second = app.Status();
    ASSERT_TRUE(second);
    if (!second) {
        return;
    }
    EXPECT_EQ(second->descriptor, first->descriptor);
    EXPECT_NE(second->instanceId, first->instanceId);
    EXPECT_EQ(loads.load(), 2);
    EXPECT_TRUE(app.Stop());
}

TEST(PluginHostLifecycleTest, ReadinessOfStandaloneComputeUsesListenerAndCurrentGeneration)
{
    auto options = Options();
    options.platformEndpoint.clear();
    std::atomic<int> loads{0};
    PluginHostApp app(options, Loader(loads));
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    EXPECT_FALSE(app.WaitForReady(deadline));
    std::string error;
    ASSERT_TRUE(app.Start(error)) << error;
    EXPECT_TRUE(app.WaitForReady(deadline));
    EXPECT_FALSE(app.WaitForReady(std::chrono::steady_clock::now()));
    EXPECT_FALSE(app.WaitForReady(deadline, [&] {
        EXPECT_TRUE(app.Status());
        return true;
    }));
    EXPECT_THROW(
        app.WaitForReady(deadline, []() -> bool { throw std::runtime_error("模拟观察失败"); }), std::runtime_error
    );
    // 异常观察也必须归还代次借用，不能阻止 Stop。
    EXPECT_TRUE(app.Stop());
    EXPECT_FALSE(app.WaitForReady(deadline));
    EXPECT_TRUE(app.Start(error)) << error;
    EXPECT_TRUE(app.WaitForReady(std::chrono::steady_clock::now() + std::chrono::seconds(1)));
    EXPECT_TRUE(app.Stop());
}

TEST(PluginHostLifecycleTest, StopInterruptsRegistrationReadinessAndProtectsBorrowedGeneration)
{
    auto options = Options();
    options.platformEndpoint = FreeEndpoint();
    options.registrationTimeout = std::chrono::milliseconds(20);
    options.registrationRetryBackoff = std::chrono::milliseconds(10);
    std::atomic<int> loads{0};
    PluginHostApp app(options, Loader(loads));
    std::string error;
    // 普通 Start 不要求控制节点在线，等待只由观察者显式请求。
    ASSERT_TRUE(app.Start(error)) << error;
    EXPECT_FALSE(app.WaitForReady(std::chrono::steady_clock::now() + std::chrono::milliseconds(30)));
    std::promise<void> entered;
    std::promise<void> release;
    const auto released = release.get_future().share();
    std::atomic<bool> observed{false};
    auto waiting = std::async(std::launch::async, [&] {
        return app.WaitForReady(std::chrono::steady_clock::now() + std::chrono::seconds(5), [&] {
            EXPECT_TRUE(app.Status());
            if (!observed.exchange(true)) {
                entered.set_value();
                released.wait();
            }
            return false;
        });
    });
    EXPECT_EQ(entered.get_future().wait_for(std::chrono::seconds(1)), std::future_status::ready);
    auto stopping = std::async(std::launch::async, [&] { return app.Stop(); });
    EXPECT_TRUE(WaitUntil([&] { return !app.Status(); }));
    EXPECT_EQ(stopping.wait_for(std::chrono::milliseconds(20)), std::future_status::timeout);
    EXPECT_FALSE(app.Start(error));
    release.set_value();
    EXPECT_EQ(waiting.wait_for(std::chrono::seconds(1)), std::future_status::ready);
    EXPECT_FALSE(waiting.get());
    EXPECT_TRUE(stopping.get());
    EXPECT_TRUE(app.Start(error)) << error;
    EXPECT_TRUE(app.Stop());
}

TEST(PluginHostLifecycleTest, ListenerFailureRollsBackLoadedExecutorAndCanRetry)
{
    auto options = Options();
    brpc::Server occupied;
    ASSERT_EQ(occupied.Start(options.listenEndpoint.c_str(), nullptr), 0);
    std::atomic<int> loads{0};
    auto gate = std::make_shared<ExecutionGate>();
    PluginHostApp app(options, Loader(loads, Descriptor(), gate));
    std::string error;
    EXPECT_FALSE(app.Start(error));
    EXPECT_FALSE(error.empty());
    EXPECT_FALSE(app.Status());
    EXPECT_EQ(gate->destroyed.load(), 1);
    occupied.Stop(0);
    occupied.Join();
    EXPECT_TRUE(app.Start(error)) << error;
    EXPECT_EQ(loads.load(), 2);
    EXPECT_TRUE(app.Stop());
    EXPECT_EQ(gate->destroyed.load(), 2);
}

TEST(PluginHostLifecycleTest, ExplicitZeroDisablesQueueAndCapacityCannotExceedRelease)
{
    auto options = Options();
    options.maxQueued = 0;
    options.maxQueuedSize = 0;
    options.maxResultSize = 32;
    std::atomic<int> loads{0};
    PluginHostApp app(options, Loader(loads));
    std::string error;
    ASSERT_TRUE(app.Start(error)) << error;
    const auto status = app.Status();
    ASSERT_TRUE(status);
    if (!status) {
        return;
    }
    EXPECT_EQ(status->descriptor.limits.maxQueued, 8);
    EXPECT_EQ(status->descriptor.limits.maxQueuedSize, 8192);
    EXPECT_EQ(status->descriptor.limits.maxResultSize, 1024);
    EXPECT_EQ(status->policy.maxRunning, 1U);
    EXPECT_EQ(status->policy.maxLiveSessions, 1U);
    EXPECT_EQ(status->policy.enabledOperations.front().maxResultSize, 32U);
    EXPECT_TRUE(Invoke(options, *status).IsSucceeded());
    EXPECT_TRUE(app.Stop());
    options.maxRunning = 2;
    PluginHostApp overCapacity(options, Loader(loads));
    EXPECT_FALSE(overCapacity.Start(error));
    EXPECT_NE(error.find("maxRunning"), std::string::npos);
    EXPECT_FALSE(overCapacity.Status());
}

TEST(PluginHostLifecycleTest, AdvertisementUsesConfiguredRunningCapacityWithinTheReleaseLimit)
{
    auto options = Options();
    options.maxRunning = 2;
    options.maxQueued = 0;
    auto descriptor = Descriptor();
    descriptor.limits.maxRunning = 4;
    std::atomic<int> loads{0};
    PluginHostApp app(options, Loader(loads, std::move(descriptor)));
    std::string error;
    ASSERT_TRUE(app.Start(error)) << error;
    const auto status = app.Status();
    ASSERT_TRUE(status);
    if (!status) {
        return;
    }
    EXPECT_EQ(status->descriptor.limits.maxRunning, 4U);
    EXPECT_EQ(status->policy.maxRunning, 2U);
    EXPECT_EQ(status->policy.maxLiveSessions, 2U);
    EXPECT_TRUE(Invoke(options, *status).IsSucceeded());
    EXPECT_TRUE(app.Stop());
}

TEST(PluginHostLifecycleTest, OperationCapabilityUsesSmallerInstanceBudgetAndRejectsInvalidProfile)
{
    auto options = Options();
    options.maxInputSize = 128;
    options.maxResultSize = 768;
    options.operationCapabilities = {{"echo.copy", 256, 512}};
    std::atomic<int> loads{0};
    PluginHostApp app(options, Loader(loads));
    std::string error;
    ASSERT_TRUE(app.Start(error)) << error;
    const auto status = app.Status();
    ASSERT_TRUE(status);
    if (!status) {
        return;
    }
    EXPECT_EQ(status->descriptor.limits.maxInputSize, 1024U);
    EXPECT_EQ(status->policy.enabledOperations.front().maxInputSize, 128U);
    EXPECT_EQ(status->policy.enabledOperations.front().maxResultSize, 512U);
    EXPECT_TRUE(Invoke(options, *status).IsSucceeded());
    EXPECT_TRUE(app.Stop());
    for (const auto& capabilities : std::vector<std::vector<PluginOperationCapability>>{
             {{"unknown", 64, 64}}, {{"echo.copy", 1025, 64}}, {{"echo.copy", 64, 64}, {"echo.copy", 64, 64}}
         }) {
        options.operationCapabilities = capabilities;
        PluginHostApp invalid(options, Loader(loads));
        EXPECT_FALSE(invalid.Start(error));
        EXPECT_FALSE(invalid.Status());
    }
}
TEST(PluginHostLifecycleTest, InvalidFrozenAdvertisementIsRejectedBeforePayloadResources)
{
    auto options = Options();
    options.instanceName.clear();
    options.payloadDirectory =
        std::filesystem::temp_directory_path() / ("dcp-invalid-advertisement-" + GenerateUuidV4());
    ASSERT_FALSE(std::filesystem::exists(options.payloadDirectory));
    std::atomic<int> loads{0};
    std::vector<PluginDefinition> definitions;
    auto definition = Descriptor();
    definition.release.version = "invalid";
    definitions.push_back(definition);
    definition = Descriptor();
    definition.operations.push_back(definition.operations.front());
    definitions.push_back(definition);
    definition = Descriptor();
    definition.operations.front().outputEncoding = PayloadEncoding::kUnspecified;
    definitions.push_back(definition);
    definition = Descriptor();
    definition.release.pluginId = "含\n换行";
    definitions.push_back(definition);
    for (const auto& candidate : definitions) {
        auto gate = std::make_shared<ExecutionGate>();
        PluginHostApp app(options, Loader(loads, candidate, gate));
        std::string error;
        EXPECT_FALSE(app.Start(error));
        EXPECT_FALSE(error.empty());
        EXPECT_FALSE(app.Status());
        EXPECT_EQ(gate->destroyed.load(), 1);
        EXPECT_FALSE(std::filesystem::exists(options.payloadDirectory));
        EXPECT_TRUE(app.Stop());
    }
}

TEST(PluginHostLifecycleTest, LoadFailureIsReportedAndLeavesAppRestartable)
{
    std::atomic<int> loads{0};
    PluginHostApp app(Options(), [&](std::string& error) -> std::optional<LoadedPlugin> {
        if (++loads == 1) {
            error = "模拟包摘要不一致";
            return std::nullopt;
        }
        return LoadedPlugin{Descriptor(), std::make_unique<HostEchoExecutor>()};
    });
    std::string error;
    EXPECT_FALSE(app.Start(error));
    EXPECT_EQ(error, "模拟包摘要不一致");
    EXPECT_FALSE(app.Status());
    EXPECT_TRUE(app.Start(error)) << error;
    EXPECT_EQ(loads.load(), 2);
    EXPECT_TRUE(app.Stop());
}

TEST(PluginHostLifecycleTest, StopReleasesAppLockBeforeWaitingForExecutionAndRpc)
{
    auto options = Options();
    std::atomic<int> loads{0};
    auto gate = std::make_shared<ExecutionGate>();
    std::promise<void> release;
    gate->release = release.get_future().share();
    PluginHostApp app(options, Loader(loads, Descriptor(), gate));
    std::atomic<bool> observed{false};
    gate->observeApp = [&] {
        EXPECT_FALSE(app.Status());
        observed.store(true);
    };
    std::string error;
    ASSERT_TRUE(app.Start(error)) << error;
    const auto status = app.Status();
    ASSERT_TRUE(status);
    if (!status) {
        release.set_value();
        return;
    }
    auto result = std::async(std::launch::async, [&] { return Invoke(options, *status); });
    auto entered = gate->entered.get_future();
    EXPECT_EQ(entered.wait_for(std::chrono::seconds(1)), std::future_status::ready);
    auto stopped = std::async(std::launch::async, [&] { return app.Stop(); });
    EXPECT_TRUE(WaitUntil([&] { return !app.Status(); }));
    std::string stoppingError;
    EXPECT_FALSE(app.Start(stoppingError));
    EXPECT_EQ(stopped.wait_for(std::chrono::milliseconds(10)), std::future_status::timeout);
    release.set_value();
    EXPECT_TRUE(stopped.get());
    EXPECT_NE(result.get().Code(), ExecutionCode::kSucceeded);
    EXPECT_TRUE(observed.load());
    EXPECT_EQ(gate->destroyed.load(), 1);
}

TEST(PluginHostLifecycleTest, UncleanStopRetainsExecutorAndRejectsRestart)
{
    auto options = Options();
    options.shutdownTimeout = std::chrono::milliseconds(30);
    std::atomic<int> loads{0};
    auto gate = std::make_shared<ExecutionGate>();
    std::promise<void> release;
    gate->release = release.get_future().share();
    PluginHostApp app(options, Loader(loads, Descriptor(), gate));
    std::string error;
    ASSERT_TRUE(app.Start(error)) << error;
    const auto status = app.Status();
    ASSERT_TRUE(status);
    if (!status) {
        release.set_value();
        return;
    }
    auto result = std::async(std::launch::async, [&] { return Invoke(options, *status); });
    auto entered = gate->entered.get_future();
    EXPECT_EQ(entered.wait_for(std::chrono::seconds(1)), std::future_status::ready);
    EXPECT_FALSE(app.Stop());
    EXPECT_EQ(gate->destroyed.load(), 0);
    EXPECT_FALSE(app.Start(error));
    EXPECT_EQ(loads.load(), 1);
    EXPECT_NE(result.get().Code(), ExecutionCode::kSucceeded);
    release.set_value();
    EXPECT_TRUE(WaitUntil([&] { return app.Stop(); }));
    EXPECT_EQ(gate->destroyed.load(), 1);
}

TEST(PluginHostLifecycleTest, ConcurrentStartSharesOneLoadAndStopIsIdempotent)
{
    std::atomic<int> loads{0};
    PluginHostApp app(Options(), Loader(loads));
    auto first = std::async(std::launch::async, [&] {
        std::string error;
        return app.Start(error);
    });
    auto second = std::async(std::launch::async, [&] {
        std::string error;
        return app.Start(error);
    });
    EXPECT_TRUE(first.get());
    EXPECT_TRUE(second.get());
    EXPECT_EQ(loads.load(), 1);
    auto firstStop = std::async(std::launch::async, [&] { return app.Stop(); });
    auto secondStop = std::async(std::launch::async, [&] { return app.Stop(); });
    EXPECT_TRUE(firstStop.get());
    EXPECT_TRUE(secondStop.get());
    EXPECT_FALSE(app.Status());
}

TEST(PluginHostLifecycleTest, StopDeadlineAlsoCoversRegistrationTailAndRetainsListeningGeneration)
{
    class RegistrationGate final : public node::v12::PluginRegistrationService
    {
    public:
        void RegisterPlugin(
            google::protobuf::RpcController*, const common::v12::PluginInstanceAdvertisement*,
            common::v12::RegisterPluginResponse* response, google::protobuf::Closure* done
        ) override
        {
            brpc::ClosureGuard guard(done);

            response->set_success(true);
        }
        void PluginHeartbeat(
            google::protobuf::RpcController*, const common::v12::PluginHeartbeatRequest*,
            common::v12::PluginHeartbeatResponse* response, google::protobuf::Closure* done
        ) override
        {
            brpc::ClosureGuard guard(done);
            entered.set_value();
            release.wait();

            response->set_registered(true);
        }
        std::promise<void> entered;
        std::shared_future<void> release;
    } registration;
    std::promise<void> release;
    registration.release = release.get_future().share();
    brpc::Server server;
    ASSERT_EQ(server.AddService(&registration, brpc::SERVER_DOESNT_OWN_SERVICE), 0);
    ASSERT_EQ(server.Start("127.0.0.1:0", nullptr), 0);
    auto options = Options();
    options.platformEndpoint = "127.0.0.1:" + std::to_string(server.listen_address().port);
    options.heartbeatInterval = std::chrono::milliseconds(1);
    options.shutdownTimeout = std::chrono::milliseconds(30);
    options.registrationTimeout = std::chrono::milliseconds(2000);
    std::atomic<int> loads{0};
    PluginHostApp app(options, Loader(loads));
    std::string error;
    const bool started = app.Start(error);
    EXPECT_TRUE(started) << error;
    if (started) {
        const auto entered = registration.entered.get_future().wait_for(std::chrono::seconds(1));
        EXPECT_EQ(entered, std::future_status::ready);
        if (entered == std::future_status::ready) {
            const auto status = app.Status();
            EXPECT_TRUE(status);
            const auto before = std::chrono::steady_clock::now();
            EXPECT_FALSE(app.Stop());
            EXPECT_LT(std::chrono::steady_clock::now() - before, std::chrono::milliseconds(500));
            EXPECT_FALSE(app.Start(error));
            EXPECT_EQ(loads.load(), 1);
            brpc::Channel channel;
            EXPECT_EQ(channel.Init(options.listenEndpoint.c_str(), nullptr), 0);
            brpc::Controller controller;
            controller.set_timeout_ms(500);
            execution::v12::ExecutionControlService_Stub stub(&channel);
            execution::v12::QueryExecutionStateRequest request;
            request.set_task_id(GenerateUuidV4());
            request.set_expected_instance_id(status ? status->instanceId : std::string{});
            execution::v12::ExecutionStateResponse response;
            stub.QueryExecutionState(&controller, &request, &response, nullptr);
            EXPECT_FALSE(controller.Failed());
            EXPECT_TRUE(response.has_unknown());
            EXPECT_TRUE(response.unknown());
        }
    }
    release.set_value();
    EXPECT_TRUE(WaitUntil([&] { return app.Stop(); }));
    server.Stop(0);
    server.Join();
}

}  // namespace
}  // namespace dcp::plugin

namespace dcp::plugin {
namespace {
struct DestructionGate
{
    std::promise<void> entered;
    std::shared_future<void> release;
};

class TailBlockingExecutor final : public PluginExecutor
{
public:
    TailBlockingExecutor(std::shared_ptr<ExecutionGate> execution, std::shared_ptr<DestructionGate> destruction)
        : m_execution(std::move(execution))
        , m_destruction(std::move(destruction))
    {
    }
    ~TailBlockingExecutor() override
    {
        m_destruction->entered.set_value();
        m_destruction->release.wait();
    }
    ExecutorOutcome Execute(const ExecutionRequest& request, const PluginExecutionContext&) override
    {
        m_execution->entered.set_value();
        m_execution->release.wait();
        return ExecutorOutcome::Succeeded(request.inputData);
    }

private:
    std::shared_ptr<ExecutionGate> m_execution;
    std::shared_ptr<DestructionGate> m_destruction;
};

TEST(PluginHostLifecycleTest, ConcurrentStopWaitsForCurrentRetryAfterUncleanAttempt)
{
    auto execution = std::make_shared<ExecutionGate>();
    std::promise<void> releaseExecution;
    execution->release = releaseExecution.get_future().share();
    auto destruction = std::make_shared<DestructionGate>();
    std::promise<void> releaseDestruction;
    destruction->release = releaseDestruction.get_future().share();
    auto options = Options();
    options.shutdownTimeout = std::chrono::milliseconds(30);
    PluginHostApp app(options, [execution, destruction](std::string&) {
        return std::optional<LoadedPlugin>(
            LoadedPlugin{Descriptor(), std::make_unique<TailBlockingExecutor>(execution, destruction)}
        );
    });
    std::string error;
    ASSERT_TRUE(app.Start(error)) << error;
    auto result = std::async(std::launch::async, [&] { return Invoke(options, *app.Status()); });
    EXPECT_EQ(execution->entered.get_future().wait_for(std::chrono::seconds(1)), std::future_status::ready);
    EXPECT_FALSE(app.Stop());
    releaseExecution.set_value();
    result.get();
    auto retry = std::async(std::launch::async, [&] {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (std::chrono::steady_clock::now() < deadline) {
            if (app.Stop()) {
                return true;
            }
            std::this_thread::yield();
        }
        return false;
    });
    // 准确进入本次整代析构，测试不依赖休眠推断 Stop 的先后顺序。
    EXPECT_EQ(destruction->entered.get_future().wait_for(std::chrono::seconds(1)), std::future_status::ready);
    auto concurrent = std::async(std::launch::async, [&] { return app.Stop(); });
    EXPECT_EQ(concurrent.wait_for(std::chrono::milliseconds(100)), std::future_status::timeout)
        << "本次整代析构尚未完成，并发 Stop 不得返回旧结果";
    releaseDestruction.set_value();
    EXPECT_TRUE(retry.get());
    EXPECT_TRUE(concurrent.get());
}

TEST(PluginHostLifecycleTest, OwnedResourcesFailureRetainsExecutorAndOriginalDeadline)
{
    const auto gate = std::make_shared<ExecutionGate>();
    auto options = Options();
    options.shutdownTimeout = std::chrono::milliseconds(100);
    bool ready = false;
    int drains = 0;
    std::optional<std::chrono::steady_clock::time_point> firstDeadline;
    PluginHostApp app(options, [&](std::string&) {
        LoadedPlugin loaded{Descriptor(), std::make_unique<HostEchoExecutor>(gate)};
        loaded.drainOwnedResources = [&](std::chrono::steady_clock::time_point deadline) {
            ++drains;
            EXPECT_EQ(gate->destroyed.load(), 0);
            if (firstDeadline) {
                EXPECT_EQ(deadline, *firstDeadline);
            } else {
                firstDeadline = deadline;
            }
            return ready;
        };
        return std::optional<LoadedPlugin>(std::move(loaded));
    });
    std::string error;
    ASSERT_TRUE(app.Start(error)) << error;
    EXPECT_FALSE(app.Stop());
    EXPECT_EQ(drains, 1);
    EXPECT_EQ(gate->destroyed.load(), 0);
    EXPECT_FALSE(app.Start(error));
    ready = true;
    EXPECT_TRUE(WaitUntil([&] { return app.Stop(); }));
    EXPECT_GE(drains, 2);
    EXPECT_EQ(gate->destroyed.load(), 1);
    const auto completedDrains = drains;
    EXPECT_TRUE(app.Stop());
    EXPECT_EQ(drains, completedDrains);
}

TEST(PluginHostLifecycleTest, OwnedResourcesExceptionCanBeRetriedWithoutDestruction)
{
    const auto gate = std::make_shared<ExecutionGate>();
    bool fail = true;
    PluginHostApp app(Options(), [&](std::string&) {
        LoadedPlugin loaded{Descriptor(), std::make_unique<HostEchoExecutor>(gate)};
        loaded.drainOwnedResources = [&](std::chrono::steady_clock::time_point) {
            if (fail) {
                throw std::runtime_error("测试资源尚未退出");
            }
            return true;
        };
        return std::optional<LoadedPlugin>(std::move(loaded));
    });
    std::string error;
    ASSERT_TRUE(app.Start(error)) << error;
    EXPECT_FALSE(app.Stop());
    EXPECT_EQ(gate->destroyed.load(), 0);
    fail = false;
    EXPECT_TRUE(WaitUntil([&] { return app.Stop(); }));
    EXPECT_EQ(gate->destroyed.load(), 1);
}
}  // namespace
}  // namespace dcp::plugin
