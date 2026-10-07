#include <atomic>
#include <chrono>
#include <future>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>

#include <brpc/controller.h>
#include <brpc/server.h>
#include <gtest/gtest.h>

#include "Identity/Uuid.h"
#include "common/Protocol/ExecutionV4Codec.h"
#include "common/Protocol/SubtaskClient.h"
#include "rpc/task/TaskInvocationRpc.h"
#include "runtime/task/TaskService.h"

namespace dcp {
namespace {
using namespace std::chrono_literals;
using execution_contract::ExecutionCode;
using execution_contract::ExecutionOutcome;

class TaskInvocationRpcTest : public ::testing::Test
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
        m_tasks.ConfigureScopes(
            m_nodeId, [this] { return m_controlId; },
            [](const execution_contract::ExecutionInvocation&) -> std::optional<ExecutionOutcome> {
                return std::nullopt;
            }
        );
        ASSERT_TRUE(m_tasks.Start());
        m_scope = {GenerateUuidV4(),
                   {},
                   {},
                   GenerateUuidV4(),
                   m_controlId,
                   m_nodeId,
                   m_pluginId,
                   PluginOperationKind::kWorkflow,
                   0};
        m_scope.taskId = m_scope.rootTaskId;
        auto invocation = Invocation();
        invocation.callerScope.reset();
        invocation.request.scope = m_scope;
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
        EXPECT_TRUE(m_tasks.ReportExecutionState({m_scope, execution_contract::ExecutionPhase::kDrained, {}, {}, {}}));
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
        invocation.callerScope = m_scope;
        invocation.remainingTimeoutMs = 2000;
        return invocation;
    }
    PluginDescriptor m_descriptor;
    std::string m_nodeId = GenerateUuidV4();
    std::string m_controlId = GenerateUuidV4();
    std::string m_pluginId = GenerateUuidV4();
    execution_contract::TaskScope m_scope;
    execution_contract::ExecutionInvocation m_metadata;
    execution_contract::ExecutionDone m_parentDone;
    PluginDirectory m_directory;
    PluginService m_plugins{
        {},
        m_directory,
        [this](
            worker::PluginTarget, execution_contract::ExecutionInvocation, worker::TimePoint,
            execution_contract::ExecutionDone done
        ) { m_parentDone = std::move(done); }
    };
    TaskService m_tasks{{64}, m_plugins};
};

TEST_F(TaskInvocationRpcTest, InlineCompletionThenThrowCannotWriteReplyAgain)
{
    TaskInvocationRpc rpc(
        m_tasks, m_nodeId,
        [](execution_contract::ExecutionInvocation, worker::TimePoint, execution_contract::ChildDone done) {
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
    execution::v4::ExecuteRequest request;
    protocol::v4::WriteInvocation(Invocation(), m_nodeId, &request);
    task::v4::InvokeChildResponse response;
    brpc::Controller controller;
    rpc.InvokeChild(&controller, &request, &response, &complete);
    EXPECT_EQ(complete.calls, 1);
    EXPECT_EQ(response.execution().error().message(), "首次结果");
    EXPECT_FALSE(controller.Failed());
}

TEST_F(TaskInvocationRpcTest, ComputeOrChangedScopeCannotReachChildPort)
{
    std::atomic<int> calls{0};
    TaskInvocationRpc rpc(
        m_tasks, m_nodeId,
        [&calls](execution_contract::ExecutionInvocation, worker::TimePoint, execution_contract::ChildDone) {
            ++calls;
        },
        4096
    );
    for (const bool compute : {false, true}) {
        auto invocation = Invocation();
        if (!invocation.callerScope) {
            FAIL() << "测试调用缺少父scope";
            return;
        }
        if (compute) {
            invocation.callerScope->kind = PluginOperationKind::kCompute;
        } else {
            invocation.callerScope->scopeId = GenerateUuidV4();
        }
        execution::v4::ExecuteRequest request;
        protocol::v4::WriteInvocation(std::move(invocation), m_nodeId, &request);
        task::v4::InvokeChildResponse response;
        brpc::Controller controller;
        rpc.InvokeChild(&controller, &request, &response, nullptr);
        EXPECT_TRUE(response.execution().has_error());
    }
    EXPECT_EQ(calls.load(), 0);
}

TEST_F(TaskInvocationRpcTest, ZeroByteCallAndCancelledCompletionTailRemainTracked)
{
    std::promise<execution_contract::ChildDone> entered;
    auto pending = entered.get_future();
    TaskInvocationRpc rpc(
        m_tasks, m_nodeId,
        [&entered](
            execution_contract::ExecutionInvocation invocation, worker::TimePoint, execution_contract::ChildDone done
        ) {
            EXPECT_TRUE(invocation.request.input.data.empty());
            entered.set_value(std::move(done));
        },
        4096
    );
    brpc::Server server;
    ASSERT_EQ(server.AddService(&rpc, brpc::SERVER_DOESNT_OWN_SERVICE), 0);
    ASSERT_EQ(server.Start("127.0.0.1:0", nullptr), 0);
    SubtaskClient client("127.0.0.1:" + std::to_string(server.listen_address().port), TaskRpcDestination::kLocalNode);
    std::promise<void> completionEntered;
    auto completionPending = completionEntered.get_future();
    std::promise<void> release;
    auto released = release.get_future().share();
    client.InvokeAsync(
        Invocation(), std::chrono::steady_clock::now() + 2s,
        [&completionEntered, released](execution_contract::ChildOutcome) {
            completionEntered.set_value();
            released.wait();
        }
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
TEST_F(TaskInvocationRpcTest, ExecutionScopeCanBeClaimedOnlyOnce)
{
    auto first = m_metadata;
    EXPECT_FALSE(m_tasks.AuthorizeExecution(first, first.request.input.data.size()));
    auto duplicate = m_metadata;
    EXPECT_TRUE(m_tasks.AuthorizeExecution(duplicate, duplicate.request.input.data.size()));
}

}  // namespace
}  // namespace dcp
