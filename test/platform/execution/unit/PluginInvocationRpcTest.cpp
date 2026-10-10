#include <atomic>
#include <chrono>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <brpc/controller.h>
#include <brpc/server.h>
#include <gtest/gtest.h>

#include "execution/NodeExecutionService.h"
#include "execution/PluginInvocationRpc.h"
#include "infra/identity/Uuid.h"
#include "plugins/framework/execution/PluginTaskRpcBinding.h"
#include "transport/ExecutionV5Codec.h"
#include "transport/TaskInvocationClient.h"

namespace dcp {
namespace {
using namespace std::chrono_literals;
using execution_contract::ExecutionCode;
using execution_contract::ExecutionOutcome;

class PluginInvocationRpcTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_descriptor.pluginId = "test.workflow";
        m_descriptor.displayName = "子调用边界测试";
        m_descriptor.version = "1.0.0";
        m_descriptor.packageDigest.assign(64, 'a');
        m_descriptor.operations = {
            {"run",
             {"test.input", 1, execution_contract::PayloadEncoding::kJson},
             {"test.output", 1, execution_contract::PayloadEncoding::kJson},
             PluginOperationKind::kWorkflow}
        };
        ASSERT_TRUE(m_plugins.Start());
        ASSERT_TRUE(m_directory.ReplaceVerified({m_pluginId, "127.0.0.1:9999", m_descriptor, "测试"}).IsSuccess());
        m_tasks.ConfigureTasks(
            m_nodeId, [this] { return m_controlId; },
            [](const execution_contract::ExecutionInvocation&) -> std::optional<ExecutionOutcome> {
                return std::nullopt;
            }
        );
        ASSERT_TRUE(m_tasks.Start());
        m_taskId = GenerateUuidV4();
        auto invocation = Invocation();
        invocation.callerTaskId.reset();
        invocation.request.taskId = m_taskId;
        invocation.request.rootTaskId = m_taskId;
        invocation.expectedNodeInstanceId = m_nodeId;
        invocation.expectedControlInstanceId = m_controlId;
        invocation.expectedPluginInstanceId = m_pluginId;
        m_metadata = invocation;
        m_tasks.ExecuteAsync(std::move(invocation), std::chrono::steady_clock::now() + 10s, [](ExecutionOutcome) {});
        ASSERT_TRUE(m_parentDone);
    }
    void TearDown() override
    {
        if (m_parentDone) {
            auto complete = std::move(m_parentDone);
            complete(ExecutionOutcome::Failed(ExecutionCode::kUnavailable, "结束测试父任务"));
        }
        // 假端口的完成闭包已销毁，此处显式交付真实退出，不能用逻辑失败冒充排空。
        EXPECT_TRUE(m_tasks.ReportExecutionState({m_taskId, execution_contract::ExecutionPhase::kDrained, {}, {}, {}}));
        EXPECT_TRUE(m_tasks.Stop());
        m_plugins.Stop();
    }
    execution_contract::ExecutionInvocation Invocation()
    {
        execution_contract::ExecutionInvocation invocation;
        invocation.target = {m_descriptor.pluginId, m_descriptor.version, m_descriptor.packageDigest};
        invocation.request.requestId = GenerateUuidV4();
        invocation.request.operation = "run";
        invocation.request.input = {"test.input", 1, execution_contract::PayloadEncoding::kJson, {}};
        invocation.callerTaskId = m_taskId;
        invocation.requesterInstanceId = m_pluginId;
        invocation.remainingTimeoutMs = 2000;
        return invocation;
    }
    PluginDescriptor m_descriptor;
    std::string m_nodeId = GenerateUuidV4();
    std::string m_controlId = GenerateUuidV4();
    std::string m_pluginId = GenerateUuidV4();
    std::string m_taskId;
    execution_contract::ExecutionInvocation m_metadata;
    execution_contract::ExecutionDone m_parentDone;
    PluginDirectory m_directory;
    PluginService m_plugins{
        {},
        m_directory,
        [this](
            node_execution::PluginTarget, execution_contract::ExecutionInvocation, node_execution::TimePoint,
            execution_contract::ExecutionDone done
        ) { m_parentDone = std::move(done); }
    };
    NodeExecutionService m_tasks{{64}, m_plugins};
};

TEST_F(PluginInvocationRpcTest, InlineCompletionThenThrowCannotWriteReplyAgain)
{
    PluginInvocationRpc rpc(
        m_tasks, m_nodeId,
        [](execution_contract::ExecutionInvocation, node_execution::TimePoint, execution_contract::ChildDone done) {
            done({ExecutionOutcome::Failed(ExecutionCode::kExecutionFailed, "首次结果")});
            done({ExecutionOutcome::Failed(ExecutionCode::kInternal, "重复结果")});
            throw std::runtime_error("内联完成后的发起异常");
        },
        4096
    );
    struct Completion final : google::protobuf::Closure
    {
        int calls = 0;
        void Run() override { ++calls; }
    } complete;
    task::v5::InvokeChildRequest request;
    protocol::v5::WriteChildInvocation(Invocation(), m_nodeId, &request);
    task::v5::InvokeChildResponse response;
    brpc::Controller controller;
    rpc.InvokeChild(&controller, &request, &response, &complete);
    EXPECT_EQ(complete.calls, 1);
    EXPECT_EQ(response.execution().error().message(), "首次结果");
    EXPECT_FALSE(controller.Failed());
}

TEST_F(PluginInvocationRpcTest, WrongCallerInstanceOrTaskCannotReachChildPort)
{
    std::atomic<int> calls{0};
    PluginInvocationRpc rpc(
        m_tasks, m_nodeId,
        [&calls](execution_contract::ExecutionInvocation, node_execution::TimePoint, execution_contract::ChildDone) {
            ++calls;
        },
        4096
    );
    for (const bool compute : {false, true}) {
        auto invocation = Invocation();
        if (!invocation.callerTaskId) {
            FAIL() << "测试调用缺少父scope";
            return;
        }
        if (compute) {
            invocation.requesterInstanceId = GenerateUuidV4();
        } else {
            *invocation.callerTaskId = GenerateUuidV4();
        }
        task::v5::InvokeChildRequest request;
        protocol::v5::WriteChildInvocation(std::move(invocation), m_nodeId, &request);
        task::v5::InvokeChildResponse response;
        brpc::Controller controller;
        rpc.InvokeChild(&controller, &request, &response, nullptr);
        EXPECT_TRUE(response.execution().has_error());
    }
    EXPECT_EQ(calls.load(), 0);
}

TEST_F(PluginInvocationRpcTest, ZeroByteCallAndCancelledCompletionTailRemainTracked)
{
    std::promise<execution_contract::ChildDone> entered;
    auto pending = entered.get_future();
    PluginInvocationRpc rpc(
        m_tasks, m_nodeId,
        [&entered](
            execution_contract::ExecutionInvocation invocation, node_execution::TimePoint,
            execution_contract::ChildDone done
        ) {
            EXPECT_TRUE(invocation.request.input.InlineData().empty());
            entered.set_value(std::move(done));
        },
        4096
    );
    brpc::Server server;
    ASSERT_EQ(server.AddService(&rpc, brpc::SERVER_DOESNT_OWN_SERVICE), 0);
    ASSERT_EQ(server.Start("127.0.0.1:0", nullptr), 0);
    TaskInvocationClient client(
        "127.0.0.1:" + std::to_string(server.listen_address().port), plugin::BindPluginTaskRpc(), m_pluginId
    );
    std::promise<void> completionEntered;
    auto completionPending = completionEntered.get_future();
    std::promise<void> release;
    auto released = release.get_future().share();
    client.InvokeAsync(
        Invocation(), std::chrono::steady_clock::now() + 2s,
        [&completionEntered, released](execution_contract::ChildOutcome) {
            completionEntered.set_value();
            released.wait();
        },
        m_nodeId
    );
    ASSERT_EQ(pending.wait_for(2s), std::future_status::ready);
    auto late = pending.get();
    EXPECT_FALSE(client.WaitDrained(10ms));
    client.Close();
    EXPECT_EQ(completionPending.wait_for(2s), std::future_status::ready);
    EXPECT_FALSE(client.WaitDrained(10ms));
    release.set_value();
    late({ExecutionOutcome::Failed(ExecutionCode::kUnavailable, "晚到服务器完成")});
    late = {};
    EXPECT_TRUE(client.WaitDrained(2s));
    server.Stop(0);
    server.Join();
}
TEST_F(PluginInvocationRpcTest, ExecutionScopeCanBeClaimedOnlyOnce)
{
    auto first = m_metadata;
    EXPECT_FALSE(m_tasks.AuthorizeExecution(first, first.request.input.ByteSize()));
    auto duplicate = m_metadata;
    EXPECT_TRUE(m_tasks.AuthorizeExecution(duplicate, duplicate.request.input.ByteSize()));
}

TEST_F(PluginInvocationRpcTest, ChangedSelectionCannotClaimExecution)
{
    const std::vector<std::function<void(execution_contract::ExecutionInvocation&)>> changes{
        [](auto& invocation) { invocation.requesterInstanceId = GenerateUuidV4(); },
        [](auto& invocation) { invocation.expectedNodeInstanceId = GenerateUuidV4(); },
        [](auto& invocation) { invocation.expectedControlInstanceId = GenerateUuidV4(); },
        [](auto& invocation) { invocation.expectedPluginInstanceId = GenerateUuidV4(); },
        [](auto& invocation) { invocation.request.rootTaskId = GenerateUuidV4(); },
        [](auto& invocation) { invocation.target.pluginId = "test.other"; },
        [](auto& invocation) { invocation.target.version = "2.0.0"; },
        [](auto& invocation) { invocation.target.packageDigest.assign(64, 'b'); },
        [](auto& invocation) { invocation.request.operation = "other"; },
        [](auto& invocation) {
            invocation.request.input.SetInlineSchema(
                {"test.other", invocation.request.input.SchemaVersion(), invocation.request.input.Encoding()}
            );
        },
        [](auto& invocation) {
            invocation.request.input.SetInlineSchema(
                {invocation.request.input.SchemaId(), invocation.request.input.SchemaVersion() + 1,
                 invocation.request.input.Encoding()}
            );
        },
        [](auto& invocation) {
            invocation.request.input.SetInlineSchema(
                {invocation.request.input.SchemaId(), invocation.request.input.SchemaVersion(),
                 execution_contract::PayloadEncoding::kProtobuf}
            );
        },
    };
    for (const auto& change : changes) {
        auto changed = m_metadata;
        change(changed);
        EXPECT_TRUE(m_tasks.AuthorizeExecution(changed, changed.request.input.ByteSize()));
    }
    auto unchanged = m_metadata;
    EXPECT_FALSE(m_tasks.AuthorizeExecution(unchanged, unchanged.request.input.ByteSize()));
}

TEST_F(PluginInvocationRpcTest, ReportFromAnotherPluginCannotChangeKnownTask)
{
    const execution_contract::ExecutionState state{m_taskId, execution_contract::ExecutionPhase::kReturned, {}, {}, {}};
    EXPECT_FALSE(m_tasks.ReportExecutionState(state, GenerateUuidV4()));
    const auto unchanged = m_tasks.QueryExecutionState(m_taskId);
    ASSERT_TRUE(unchanged);
    if (!unchanged) {
        return;
    }
    EXPECT_EQ(unchanged->phase, execution_contract::ExecutionPhase::kAccepted);
    EXPECT_TRUE(m_tasks.ReportExecutionState(state, m_pluginId));
}

TEST(TaskMonitorTest, SlowQueriesVisitRecordsBeyondFirstBatchAndRetryStop)
{
    PluginDirectory directory;
    const auto pluginId = GenerateUuidV4();
    PluginDescriptor descriptor;
    descriptor.pluginId = "test.monitor";
    descriptor.displayName = "退出收敛测试";
    descriptor.version = "1.0.0";
    descriptor.packageDigest.assign(64, 'a');
    descriptor.limits.maxQueued = 128;
    descriptor.operations = {{"run", {"test.input", 1}, {"test.output", 1}, PluginOperationKind::kWorkflow}};
    ASSERT_TRUE(directory.ReplaceVerified({pluginId, "127.0.0.1:9998", descriptor, "测试"}).IsSuccess());
    std::vector<execution_contract::ExecutionDone> calls;
    PluginService plugins(
        {}, directory,
        [&calls](
            node_execution::PluginTarget, execution_contract::ExecutionInvocation, node_execution::TimePoint,
            execution_contract::ExecutionDone done
        ) { calls.push_back(std::move(done)); }
    );
    ASSERT_TRUE(plugins.Start());
    NodeExecutionService tasks({128}, plugins);
    const auto nodeId = GenerateUuidV4();
    const auto controlId = GenerateUuidV4();
    tasks.ConfigureTasks(
        nodeId, [controlId] { return controlId; },
        [](execution_contract::ExecutionInvocation&) -> std::optional<ExecutionOutcome> { return std::nullopt; }
    );
    std::atomic<bool> drain{false};
    std::atomic<int> cancellations{0};
    std::mutex mutex;
    std::set<std::string> observed;
    tasks.ConfigureLifecycle(
        [&](const node_execution::RuntimeToken&, const std::string& taskId) {
            std::this_thread::sleep_for(2ms);
            {
                std::lock_guard<std::mutex> lock(mutex);
                observed.insert(taskId);
            }
            return std::optional<execution_contract::ExecutionState>{
                {taskId,
                 drain ? execution_contract::ExecutionPhase::kDrained : execution_contract::ExecutionPhase::kAccepted,
                 {},
                 {},
                 {}}
            };
        },
        [&](const node_execution::RuntimeToken&, const std::string&, ExecutionCode) { return ++cancellations > 1; },
        [](const execution_contract::ExecutionState&, const std::string&) { return true; }
    );
    ASSERT_TRUE(tasks.Start());
    for (std::size_t index = 0; index < 65; ++index) {
        const auto rootId = GenerateUuidV4();
        execution_contract::ExecutionInvocation invocation;
        invocation.target = {descriptor.pluginId, descriptor.version, descriptor.packageDigest};
        invocation.request = {
            GenerateUuidV4(), "run", {"test.input", 1, execution_contract::PayloadEncoding::kJson, {}}
        };
        invocation.request.taskId = std::string{rootId};
        invocation.expectedPluginInstanceId = pluginId;
        invocation.request.rootTaskId = rootId;
        invocation.expectedControlInstanceId = controlId;
        invocation.expectedNodeInstanceId = nodeId;
        tasks.ExecuteAsync(std::move(invocation), node_execution::TimePoint::clock::now() + 10s, [](ExecutionOutcome) {
        });
    }
    EXPECT_EQ(calls.size(), 65U);
    tasks.Close();
    const auto deadline = node_execution::TimePoint::clock::now() + 2s;
    std::size_t visited = 0;
    while (node_execution::TimePoint::clock::now() < deadline) {
        {
            std::lock_guard<std::mutex> lock(mutex);
            visited = observed.size();
        }
        if (visited == 65 && cancellations.load() > 65) {
            break;
        }
        std::this_thread::sleep_for(5ms);
    }
    EXPECT_EQ(visited, 65U);
    EXPECT_GT(cancellations.load(), 65);
    for (auto& done : calls) {
        done(ExecutionOutcome::Failed(ExecutionCode::kStopping, "测试执行已退出"));
        done = {};
    }
    drain = true;
    EXPECT_TRUE(tasks.Stop());
    plugins.Stop();
}

}  // namespace
}  // namespace dcp
