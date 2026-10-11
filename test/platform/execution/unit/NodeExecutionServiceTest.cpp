/**
 * @file NodeExecutionServiceTest.cpp
 * @brief Worker 同步计算与容量门禁测试
 */

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <future>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <brpc/closure_guard.h>
#include <brpc/server.h>
#include <gtest/gtest.h>

#include "execution/ExecutionControlClient.h"
#include "execution/NodeExecutionService.h"
#include "execution/PluginClient.h"
#include "execution/PluginDirectory.h"
#include "execution/PluginService.h"
#include "infra/identity/Uuid.h"
#include "plugin_runtime_v7.pb.h"
#include "support/AsyncExecution.h"
#include "support/ExecutionFixture.h"
#include "support/ExecutionResultTestSupport.h"
#include "support/InvocationTestSupport.h"
#include "support/PluginAdvertisementTestSupport.h"
#include "support/PluginCapabilitiesTestSupport.h"
#include "transport/ExecutionV7Codec.h"

namespace dcp {
using dcp::execution_contract::ExecutionSuccess;
namespace {

class FakePluginRuntime final : public dcp::plugin::v7::PluginRuntimeService
{
public:
    void Probe(
        google::protobuf::RpcController*, const dcp::plugin::v7::ProbeRequest*,
        dcp::plugin::v7::ProbeResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard doneGuard(done);
        response->set_protocol_version(7);
        response->set_instance_id(test::kTestInstanceId);
        response->set_instance_name("测试实例");
        protocol::v7::WriteAdvertisement(
            dcp::test::AdvertisePublication(test::TestDescriptor()), response->mutable_plugin()
        );
    }

    void Execute(
        google::protobuf::RpcController*, const execution::v7::ExecuteRequest* request,
        execution::v7::ExecuteResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard doneGuard(done);
        {
            std::unique_lock<std::mutex> lock(m_mutex);
            m_entered = true;
            m_condition.notify_all();
            m_condition.wait(lock, [this]() { return !m_blocked; });
        }
        auto outcome =
            m_success
                ? dcp::plugin::ExecutorOutcome::Succeeded(request->input().inline_payload().data())
                : dcp::plugin::ExecutorOutcome::Failed(execution_contract::ExecutionCode::kExecutionFailed, "插件拒绝");
        auto reply = dcp::test::CompleteExecutorResult(
            std::move(outcome), test::TestSelection(),
            {"echo.output", 1, execution_contract::PayloadEncoding::kProtobuf}, test::kTestInstanceId
        );
        protocol::v7::WriteOutcome(
            request->request_id(), test::TestSelection(),
            {"echo.output", 1, execution_contract::PayloadEncoding::kProtobuf}, test::kTestInstanceId, std::move(reply),
            response
        );
    }

    bool Start()
    {
        if (m_server.AddService(this, brpc::SERVER_DOESNT_OWN_SERVICE) != 0) {
            return false;
        }
        return m_server.Start("127.0.0.1:0", nullptr) == 0;
    }

    void Stop()
    {
        Release();
        m_server.Stop(0);
        m_server.Join();
    }

    std::string Endpoint() const { return "127.0.0.1:" + std::to_string(m_server.listen_address().port); }

    void Block()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_blocked = true;
        m_entered = false;
    }

    bool WaitEntered()
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        return m_condition.wait_for(lock, std::chrono::seconds(1), [this]() { return m_entered; });
    }

    void Release()
    {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_blocked = false;
        }
        m_condition.notify_all();
    }

    bool m_success = true;

private:
    brpc::Server m_server;
    std::mutex m_mutex;
    std::condition_variable m_condition;
    bool m_blocked = false;
    bool m_entered = false;
};

class NodeExecutionServiceTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        ASSERT_TRUE(m_runtime.Start());
        node_execution::RegisterPluginCommand command;
        command.descriptor = test::TestDescriptor();
        command.instanceName = "测试实例";
        command.instanceId = test::kTestInstanceId;
        command.rpcEndpoint = m_runtime.Endpoint();
        ASSERT_TRUE(m_directory.ReplaceVerified(test::EnabledRegistration(command)).IsSuccess());
        m_taskService = std::make_unique<NodeExecutionService>(NodeExecutionOptions{1}, m_pluginService);
        ASSERT_TRUE(m_taskService->Start());
    }

    void TearDown() override
    {
        m_runtime.Release();
        m_taskService.reset();
        m_runtime.Stop();
    }

    FakePluginRuntime m_runtime;
    PluginDirectory m_directory;
    PluginClient m_client;
    PluginService m_pluginService{
        {},
        m_directory,
        [&](node_execution::PluginTarget target, execution_contract::BoundExecution invocation,
            node_execution::TimePoint deadline, execution_contract::ExecutionDone done) {
            m_client.ExecuteAsync(std::move(target), std::move(invocation), deadline, std::move(done));
        }
    };
    std::unique_ptr<NodeExecutionService> m_taskService;
};

execution_contract::BoundExecution Command(std::string_view routeKey, std::string payload)
{
    return test::TestInvocation(std::move(payload), routeKey == "model/acoustic/12" ? "test.echo" : "test.missing");
}
node_execution::TimePoint Deadline()
{
    return node_execution::TimePoint::clock::now() + std::chrono::seconds(2);
}

TEST_F(NodeExecutionServiceTest, CalculatesThroughSelectedPlugin)
{
    const auto result = test::Execute(*m_taskService, Command("model/acoustic/12", R"({"input":1})"), Deadline());
    EXPECT_EQ(execution_contract::ExecutionCode::kSucceeded, result.Code());
    EXPECT_EQ(R"({"input":1})", std::get<ExecutionSuccess>(result.value).result.InlineData());
}

TEST_F(NodeExecutionServiceTest, ForwardsOpaqueInputAndRejectsMissingImplementation)
{
    EXPECT_EQ(
        execution_contract::ExecutionCode::kSucceeded,
        test::Execute(*m_taskService, Command("model/acoustic/12", "[]"), Deadline()).Code()
    );
    EXPECT_EQ(
        execution_contract::ExecutionCode::kNotFound,
        test::Execute(*m_taskService, Command("model/acoustic/99", "{}"), Deadline()).Code()
    );
}

TEST_F(NodeExecutionServiceTest, MapsPluginBusinessRejection)
{
    m_runtime.m_success = false;
    const auto result = test::Execute(*m_taskService, Command("model/acoustic/12", "{}"), Deadline());
    EXPECT_EQ(execution_contract::ExecutionCode::kExecutionFailed, result.Code());
}

TEST_F(NodeExecutionServiceTest, CapacityGateRejectsConcurrentCalculate)
{
    m_runtime.Block();
    auto first = execution_contract::ExecutionOutcome::Failed(execution_contract::ExecutionCode::kInternal, "未执行");
    std::thread caller([&]() { first = test::Execute(*m_taskService, Command("model/acoustic/12", "{}"), Deadline()); }
    );
    ASSERT_TRUE(m_runtime.WaitEntered());

    const auto second = test::Execute(*m_taskService, Command("model/acoustic/12", "{}"), Deadline());
    EXPECT_EQ(execution_contract::ExecutionCode::kUnavailable, second.Code());
    EXPECT_EQ("Worker 未就绪或并发容量已满", second.message);
    EXPECT_TRUE(second.WasNotStarted());
    m_runtime.Release();
    caller.join();
    EXPECT_EQ(execution_contract::ExecutionCode::kSucceeded, first.Code());
}

TEST_F(NodeExecutionServiceTest, AcquiresPermitBeforeDispatchAndInputBufferForwarding)
{
    m_runtime.Block();
    auto first = execution_contract::ExecutionOutcome::Failed(execution_contract::ExecutionCode::kInternal, "未执行");
    std::thread caller([&]() { first = test::Execute(*m_taskService, Command("model/acoustic/12", "{}"), Deadline()); }
    );
    ASSERT_TRUE(m_runtime.WaitEntered());

    // Permit 已耗尽：即使 payload 超大且非法，也必须是容量拒绝而不是解析结果，
    // 证明输入转发前先获取并发容量；平台不解析业务字节
    const std::string oversizedInvalidPayload(4 * 1024 * 1024, 'x');
    const auto rejected =
        test::Execute(*m_taskService, Command("model/acoustic/12", oversizedInvalidPayload), Deadline());
    EXPECT_EQ(execution_contract::ExecutionCode::kUnavailable, rejected.Code());
    EXPECT_EQ("Worker 未就绪或并发容量已满", rejected.message);

    m_runtime.Release();
    caller.join();
    EXPECT_EQ(execution_contract::ExecutionCode::kSucceeded, first.Code());
}

TEST_F(NodeExecutionServiceTest, StopWaitsForActiveCalculateAndRejectsLaterCalls)
{
    m_runtime.Block();
    std::thread caller([this]() { test::Execute(*m_taskService, Command("model/acoustic/12", "{}"), Deadline()); });
    ASSERT_TRUE(m_runtime.WaitEntered());
    std::atomic<bool> stopped{false};
    std::thread stopper([&]() {
        m_taskService->Stop();
        stopped.store(true, std::memory_order_release);
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    EXPECT_FALSE(stopped.load(std::memory_order_acquire));
    m_runtime.Release();
    caller.join();
    stopper.join();
    EXPECT_EQ(
        execution_contract::ExecutionCode::kUnavailable,
        test::Execute(*m_taskService, Command("model/acoustic/12", "{}"), Deadline()).Code()
    );
}

TEST_F(NodeExecutionServiceTest, AsyncReturnKeepsPermitUntilCompletionTail)
{
    m_runtime.Block();
    std::promise<void> entered;
    std::promise<void> release;
    auto released = release.get_future().share();
    m_taskService->ExecuteAsync(
        Command("model/acoustic/12", "{}"), Deadline(),
        [&](execution_contract::ExecutionOutcome result) {
            EXPECT_TRUE(result.IsSucceeded());
            entered.set_value();
            released.wait();
        }
    );
    ASSERT_TRUE(m_runtime.WaitEntered());
    EXPECT_EQ(1U, m_taskService->ActiveTaskCount());
    EXPECT_EQ(
        execution_contract::ExecutionCode::kUnavailable,
        test::Execute(*m_taskService, Command("model/acoustic/12", "{}"), Deadline()).Code()
    );
    m_runtime.Release();
    entered.get_future().wait();
    m_taskService->Close();
    auto stopped = std::async(std::launch::async, [&] { m_taskService->Stop(); });
    EXPECT_EQ(std::future_status::timeout, stopped.wait_for(std::chrono::milliseconds(20)));
    EXPECT_EQ(1U, m_taskService->ActiveTaskCount());
    const auto running = m_directory.Find(test::kTestInstanceId);
    EXPECT_TRUE(running);
    if (running) {
        EXPECT_EQ(running->activeInvocations, 1U);
    }
    release.set_value();
    stopped.get();
    EXPECT_EQ(0U, m_taskService->ActiveTaskCount());
    const auto idle = m_directory.Find(test::kTestInstanceId);
    ASSERT_TRUE(idle);
    if (idle) {
        EXPECT_EQ(idle->activeInvocations, 0U);
    }
}

std::size_t ActiveInvocations(PluginDirectory& directory, const std::string& instanceId)
{
    const auto instance = directory.Find(instanceId);
    if (!instance) {
        ADD_FAILURE() << "未找到测试实例：" << instanceId;
        return 0;
    }
    return instance->activeInvocations;
}

TEST(TaskServiceOwnershipTest, InlineCompletionAndThrowingCallbackKeepReservationUntilInitiatorReturns)
{
    PluginDirectory directory;
    node_execution::RegisterPluginCommand command;
    command.instanceId = "inline-instance";
    command.instanceName = "内联测试实例";
    command.rpcEndpoint = "127.0.0.1:9200";
    command.descriptor = test::TestDescriptor();
    ASSERT_TRUE(directory.ReplaceVerified(test::EnabledRegistration(command)).IsSuccess());
    std::promise<void> entered;
    std::promise<void> release;
    auto released = release.get_future().share();
    PluginService plugins(
        {}, directory,
        [&](node_execution::PluginTarget, execution_contract::BoundExecution, node_execution::TimePoint,
            execution_contract::ExecutionDone done) {
            done(test::Succeeded("{}"));
            entered.set_value();
            released.wait();
        }
    );
    NodeExecutionService tasks({1}, plugins);
    ASSERT_TRUE(tasks.Start());
    std::atomic<int> completions{0};
    std::thread initiator([&] {
        tasks.ExecuteAsync(test::TestInvocation(), Deadline(), [&](auto) {
            ++completions;
            throw std::runtime_error("模拟上游完成通知异常");
        });
    });
    entered.get_future().wait();
    EXPECT_EQ(completions.load(), 1);
    EXPECT_EQ(tasks.ActiveTaskCount(), 1U);
    EXPECT_EQ(ActiveInvocations(directory, "inline-instance"), 1U);
    auto stopped = std::async(std::launch::async, [&] { tasks.Stop(); });
    EXPECT_EQ(stopped.wait_for(std::chrono::milliseconds(20)), std::future_status::timeout);
    release.set_value();
    initiator.join();
    stopped.get();
    EXPECT_EQ(tasks.ActiveTaskCount(), 0U);
    EXPECT_EQ(ActiveInvocations(directory, "inline-instance"), 0U);
}

TEST(TaskServiceOwnershipTest, DuplicateCompletionAndLaunchExceptionRestoreCapacityOnce)
{
    PluginDirectory directory;
    node_execution::RegisterPluginCommand command;
    command.instanceId = "duplicate-instance";
    command.instanceName = "重复完成测试实例";
    command.rpcEndpoint = "127.0.0.1:9200";
    command.descriptor = test::TestDescriptor();
    command.descriptor.limits.maxRunning = 1;
    command.descriptor.limits.maxQueued = 0;
    ASSERT_TRUE(directory.ReplaceVerified(test::EnabledRegistration(command)).IsSuccess());
    bool failLaunch = false;
    PluginService plugins(
        {}, directory,
        [&](node_execution::PluginTarget, execution_contract::BoundExecution, node_execution::TimePoint,
            execution_contract::ExecutionDone done) {
            if (failLaunch) {
                throw std::runtime_error("模拟发起异常");
            }
            done(test::Succeeded("{}"));
            done(test::Succeeded("{}"));
        }
    );
    NodeExecutionService tasks({1}, plugins);
    ASSERT_TRUE(tasks.Start());
    int completions = 0;
    tasks.ExecuteAsync(test::TestInvocation(), Deadline(), [&](auto result) {
        EXPECT_TRUE(result.IsSucceeded());
        ++completions;
    });
    EXPECT_EQ(completions, 1);
    EXPECT_EQ(ActiveInvocations(directory, "duplicate-instance"), 0U);
    failLaunch = true;
    tasks.ExecuteAsync(test::TestInvocation(), Deadline(), [&](auto result) {
        EXPECT_EQ(result.Code(), execution_contract::ExecutionCode::kInternal);
        ++completions;
    });
    EXPECT_EQ(completions, 2);
    EXPECT_EQ(tasks.ActiveTaskCount(), 0U);
    // 发起异常沿用既有驱逐语义；新实例的容量不受旧预留释放影响。
    command.instanceId = "replacement-instance";
    ASSERT_TRUE(directory.ReplaceVerified(test::EnabledRegistration(command)).IsSuccess());
    EXPECT_EQ(ActiveInvocations(directory, "replacement-instance"), 0U);
}

class TaskServiceLifecycleTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        node_execution::RegisterPluginCommand registration;
        registration.instanceId = test::kTestInstanceId;
        registration.instanceName = "生命周期测试";
        registration.rpcEndpoint = "127.0.0.1:9201";
        registration.descriptor = test::TestDescriptor();
        ASSERT_TRUE(m_directory.ReplaceVerified(test::EnabledRegistration(registration)).IsSuccess());
        m_taskId = GenerateUuidV4();
        m_nodeId = GenerateUuidV4();
        m_controlId = GenerateUuidV4();
        m_tasks.ConfigureTasks(
            m_nodeId, [this] { return m_controlId; },
            [](const auto&) -> std::optional<execution_contract::ExecutionOutcome> { return std::nullopt; }
        );
        m_tasks.ConfigureLifecycle(
            [this](const auto&, const auto&) -> std::optional<execution_contract::ExecutionState> {
                const auto attempt = ++m_queryAttempts;
                if (m_throwQuery) {
                    if (attempt == 1) {
                        throw std::runtime_error("查询标准异常");
                    }
                    if (attempt == 2) {
                        throw 1;
                    }
                }
                if (m_queryDrained) {
                    return State(execution_contract::ExecutionPhase::kDrained);
                }
                return std::nullopt;
            },
            [this](const auto&, const auto&, auto) {
                const auto attempt = ++m_cancelAttempts;
                if (m_throwCancel) {
                    if (attempt == 1) {
                        throw std::runtime_error("取消标准异常");
                    }
                    if (attempt == 2) {
                        throw 2;
                    }
                }
                return true;
            },
            [this](const auto&, const std::string&) {
                const auto attempt = ++m_reportAttempts;
                if (m_throwReport) {
                    if (attempt == 1) {
                        throw std::runtime_error("报告标准异常");
                    }
                    if (attempt == 2) {
                        throw 3;
                    }
                }
                return m_acknowledged.load();
            }
        );
    }

    void TearDown() override
    {
        m_acknowledged = true;
        m_queryDrained = true;
        m_tail = {};
        m_tasks.ReportExecutionState(State(execution_contract::ExecutionPhase::kDrained));
        EXPECT_TRUE(m_tasks.Stop());
    }

    void Launch()
    {
        ASSERT_TRUE(m_tasks.Start());
        auto invocation = test::TestInvocation("");
        invocation.binding.taskId = m_taskId;
        invocation.binding.rootTaskId = m_taskId;
        invocation.binding.pluginInstanceId = test::kTestInstanceId;
        invocation.binding.nodeInstanceId = m_nodeId;
        invocation.binding.controlInstanceId = m_controlId;
        invocation.remainingTimeoutMs = 10000;
        m_authorization = test::Authorization(invocation);
        m_tasks.ExecuteAsync(
            std::move(invocation), node_execution::TimePoint::clock::now() + std::chrono::seconds(10), [](auto) {}
        );
        ASSERT_TRUE(m_tail);
    }

    execution_contract::ExecutionState State(execution_contract::ExecutionPhase phase) const
    {
        return {m_taskId, phase, execution_contract::ExecutionCode::kSucceeded, {}, {}};
    }

    template <typename TPredicate>
    bool WaitFor(TPredicate predicate)
    {
        const auto deadline = node_execution::TimePoint::clock::now() + std::chrono::seconds(2);
        while (!predicate() && node_execution::TimePoint::clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return predicate();
    }

    std::string m_taskId;
    std::string m_nodeId;
    std::string m_controlId;
    execution_contract::ExecutionAuthorization m_authorization;
    execution_contract::ExecutionDone m_tail;
    std::atomic<int> m_queryAttempts{0};
    std::atomic<int> m_cancelAttempts{0};
    std::atomic<int> m_reportAttempts{0};
    std::atomic<bool> m_queryDrained{false};
    std::atomic<bool> m_acknowledged{false};
    bool m_throwQuery = false;
    bool m_throwCancel = false;
    bool m_throwReport = false;
    PluginDirectory m_directory;
    PluginService m_plugins{{}, m_directory, [this](auto, auto, auto, auto done) { m_tail = std::move(done); }};
    NodeExecutionService m_tasks{{4, 1, 16, std::chrono::milliseconds(30)}, m_plugins};
};

TEST_F(TaskServiceLifecycleTest, QueriedExitRetainsReceiptUntilDelayedPluginReport)
{
    Launch();
    EXPECT_FALSE(m_tasks.AuthorizeExecution(m_authorization));
    m_acknowledged = true;
    m_tail = {};
    m_queryDrained = true;
    ASSERT_TRUE(WaitFor([this] { return ActiveInvocations(m_directory, test::kTestInstanceId) == 0; }));
    EXPECT_FALSE(m_tasks.Stop());
    EXPECT_TRUE(m_tasks.QueryExecutionState(m_taskId));
    EXPECT_FALSE(m_tasks.ReportExecutionState(State(execution_contract::ExecutionPhase::kDrained), GenerateUuidV4()));
    // 上游已接管后可拒绝重复报告，不能丢掉插件尚未取得的确认。
    m_acknowledged = false;
    EXPECT_TRUE(m_tasks.ReportExecutionState(State(execution_contract::ExecutionPhase::kDrained), test::kTestInstanceId)
    );
    EXPECT_FALSE(m_tasks.QueryExecutionState(m_taskId));
    EXPECT_TRUE(WaitFor([this] { return m_tasks.Stop(); }));
}

TEST_F(TaskServiceLifecycleTest, PortExceptionsRetainFactsAndRetryUntilReportAcknowledged)
{
    m_throwQuery = true;
    m_throwCancel = true;
    m_throwReport = true;
    Launch();
    EXPECT_TRUE(m_tasks.CancelExecution(m_taskId, execution_contract::ExecutionCode::kCancelled));
    EXPECT_TRUE(m_tasks.CancelExecution(m_taskId, execution_contract::ExecutionCode::kCancelled));
    ASSERT_TRUE(WaitFor([this] { return m_queryAttempts >= 3 && m_reportAttempts >= 3 && m_cancelAttempts >= 3; }));
    EXPECT_EQ(ActiveInvocations(m_directory, test::kTestInstanceId), 1U);
    m_tail = {};
    m_queryDrained = true;
    ASSERT_TRUE(WaitFor([this] { return ActiveInvocations(m_directory, test::kTestInstanceId) == 0; }));
    EXPECT_FALSE(m_tasks.Stop());
    ASSERT_TRUE(m_tasks.QueryExecutionState(m_taskId));
    m_acknowledged = true;
    ASSERT_TRUE(WaitFor([this] { return !m_tasks.QueryExecutionState(m_taskId); }));
    EXPECT_TRUE(m_tasks.Stop());
}

TEST_F(TaskServiceLifecycleTest, AlgorithmExitBeforeTransportRetainsCreditAndMergesOutOfOrderState)
{
    Launch();
    auto returned = State(execution_contract::ExecutionPhase::kReturned);
    returned.progress = execution_contract::ExecutionProgress{"solve", 2, 2, 2};
    ASSERT_TRUE(m_tasks.ReportExecutionState(returned));
    ASSERT_TRUE(m_tasks.ReportExecutionState(State(execution_contract::ExecutionPhase::kDrained)));
    auto old = State(execution_contract::ExecutionPhase::kAccepted);
    old.terminalCode = execution_contract::ExecutionCode::kCancelled;
    old.progress = execution_contract::ExecutionProgress{"prepare", 1, 2, 1};
    ASSERT_TRUE(m_tasks.ReportExecutionState(old));
    auto stale = old;
    stale.taskId = GenerateUuidV4();
    EXPECT_FALSE(m_tasks.ReportExecutionState(stale));
    const auto current = m_tasks.QueryExecutionState(m_taskId);
    if (!current) {
        FAIL() << "准确scope的执行事实缺失";
        return;
    }
    const auto& state = current.value();
    EXPECT_EQ(state.phase, execution_contract::ExecutionPhase::kReturned);
    EXPECT_EQ(state.terminalCode, execution_contract::ExecutionCode::kSucceeded);
    if (!state.progress) {
        FAIL() << "已报告的有序进度缺失";
        return;
    }
    EXPECT_EQ(state.progress.value().revision, 2U);
    EXPECT_EQ(ActiveInvocations(m_directory, test::kTestInstanceId), 1U);
    EXPECT_FALSE(m_tasks.Stop());
    m_tail = {};
    EXPECT_EQ(ActiveInvocations(m_directory, test::kTestInstanceId), 0U);
    m_acknowledged = true;
    EXPECT_TRUE(WaitFor([this] { return m_tasks.Stop(); }));
}

TEST_F(TaskServiceLifecycleTest, TransportExitDoesNotProveAlgorithmExitOrReturnCredit)
{
    Launch();
    m_tail = {};
    EXPECT_EQ(m_tasks.ActiveTaskCount(), 0U);
    EXPECT_EQ(ActiveInvocations(m_directory, test::kTestInstanceId), 1U);
    EXPECT_FALSE(m_tasks.Stop());
    ASSERT_TRUE(m_tasks.ReportExecutionState(State(execution_contract::ExecutionPhase::kDrained)));
    ASSERT_TRUE(m_tasks.ReportExecutionState(State(execution_contract::ExecutionPhase::kDrained)));
    EXPECT_EQ(ActiveInvocations(m_directory, test::kTestInstanceId), 0U);
    m_acknowledged = true;
    EXPECT_TRUE(WaitFor([this] { return m_tasks.Stop(); }));
}

TEST(ExecutionObservationTest, OneBlockedPluginDoesNotOccupyAllObservationWorkers)
{
    PluginDirectory directory;
    const auto slowId = GenerateUuidV4();
    const auto fastId = GenerateUuidV4();
    auto command = node_execution::RegisterPluginCommand{};
    command.descriptor = test::TestDescriptor();
    command.instanceId = slowId;
    command.instanceName = "慢实例";
    command.rpcEndpoint = "127.0.0.1:9201";
    ASSERT_TRUE(directory.ReplaceVerified(test::EnabledRegistration(command)).IsSuccess());
    command.instanceId = fastId;
    command.instanceName = "快实例";
    command.rpcEndpoint = "127.0.0.1:9202";
    ASSERT_TRUE(directory.ReplaceVerified(test::EnabledRegistration(command)).IsSuccess());
    std::vector<execution_contract::ExecutionDone> tails;
    PluginService plugins({}, directory, [&](auto, auto, auto, auto done) { tails.push_back(std::move(done)); });
    ASSERT_TRUE(plugins.Start());
    NodeExecutionService tasks({8, 8, 16, std::chrono::milliseconds(200)}, plugins);
    const auto nodeId = GenerateUuidV4();
    const auto controlId = GenerateUuidV4();
    tasks.ConfigureTasks(
        nodeId, [controlId] { return controlId; },
        [](auto&) { return std::optional<execution_contract::ExecutionOutcome>{}; }
    );
    std::promise<void> slowEntered;
    auto slowReady = slowEntered.get_future();
    std::promise<void> fastEntered;
    auto fastReady = fastEntered.get_future();
    std::promise<void> release;
    auto released = release.get_future().share();
    std::atomic<bool> slowSeen{false};
    std::atomic<bool> fastSeen{false};
    tasks.ConfigureLifecycle(
        [&](const node_execution::RuntimeToken& token, const std::string& id) {
            if (token.instanceId == slowId) {
                if (!slowSeen.exchange(true)) {
                    slowEntered.set_value();
                }
                released.wait();
            } else if (!fastSeen.exchange(true)) {
                fastEntered.set_value();
            }
            return std::optional<execution_contract::ExecutionState>{
                {id, execution_contract::ExecutionPhase::kDrained, execution_contract::ExecutionCode::kSucceeded, {}, {}
                }
            };
        },
        {}, [](auto, auto) { return true; }
    );
    ASSERT_TRUE(tasks.Start());
    const auto launch = [&](const std::string& pluginId) {
        auto invocation = test::TestInvocation("");
        const auto id = GenerateUuidV4();
        invocation.binding = {id, id, controlId, nodeId, pluginId};
        tasks.ExecuteAsync(
            std::move(invocation), node_execution::TimePoint::clock::now() + std::chrono::seconds(2), [](auto) {}
        );
        return id;
    };
    std::vector<std::string> ids;
    ids.push_back(launch(slowId));
    EXPECT_EQ(slowReady.wait_for(std::chrono::seconds(1)), std::future_status::ready);
    ids.push_back(launch(slowId));
    ids.push_back(launch(slowId));
    ids.push_back(launch(slowId));
    ids.push_back(launch(fastId));
    EXPECT_EQ(fastReady.wait_for(std::chrono::milliseconds(500)), std::future_status::ready);
    tails.clear();
    // 快实例已由自己的查询完成并删除；这里只主动确认仍被阻塞查询覆盖的慢实例。
    for (std::size_t index = 0; index + 1 < ids.size(); ++index) {
        EXPECT_TRUE(tasks.ReportExecutionState(
            {ids[index],
             execution_contract::ExecutionPhase::kDrained,
             execution_contract::ExecutionCode::kSucceeded,
             {},
             {}}
        ));
    }
    // 主动报告可先确认退出，较早的查询仍借用端口；Stop 不得越过期限等待 Join。
    auto firstStop = std::async(std::launch::async, [&tasks] {
        return tasks.StopUntil(node_execution::TimePoint::clock::now() + std::chrono::milliseconds(30));
    });
    EXPECT_EQ(firstStop.wait_for(std::chrono::milliseconds(200)), std::future_status::ready);
    release.set_value();
    EXPECT_FALSE(firstStop.get());
    const auto deadline = node_execution::TimePoint::clock::now() + std::chrono::seconds(2);
    bool stopped = false;
    do {
        stopped = tasks.Stop();
        if (!stopped) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    } while (!stopped && node_execution::TimePoint::clock::now() < deadline);
    EXPECT_TRUE(stopped);
    EXPECT_EQ(tasks.ActiveTaskCount(), 0U);
    plugins.Stop();
}

TEST(ExecutionControlChannelsTest, CurrentInstanceReuseAndRetirementPreserveBorrowedOwnership)
{
    ExecutionControlChannels channels(ExecutionControlDestination::kPlugin);
    const std::string endpoint = "127.0.0.1:9201";
    const auto id = GenerateUuidV4();
    auto first = channels.Acquire(endpoint, id, [] { return true; });
    auto reused = channels.Acquire(endpoint, id, [] { return true; });
    EXPECT_EQ(first, reused);
    const auto borrowed = std::weak_ptr<ExecutionControlClient>(first);
    channels.Retire(endpoint, id);
    auto replacement = channels.Acquire(endpoint, GenerateUuidV4(), [] { return true; });
    EXPECT_NE(first, replacement);
    EXPECT_FALSE(borrowed.expired());
    first.reset();
    reused.reset();
    EXPECT_TRUE(borrowed.expired());
    auto stale = channels.Acquire(endpoint, id, [] { return false; });
    auto anotherStale = channels.Acquire(endpoint, id, [] { return false; });
    EXPECT_NE(stale, anotherStale);
}

}  // namespace
}  // namespace dcp
