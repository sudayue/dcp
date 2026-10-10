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
#include "platform/node/PluginPublication.h"
#include "plugins/framework/execution/PluginTaskRpcBinding.h"
#include "support/InvocationTestSupport.h"
#include "support/PluginCapabilitiesTestSupport.h"
#include "transport/ExecutionV6Codec.h"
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
        m_descriptor.release.pluginId = "test.workflow";
        m_descriptor.metadata.displayName = "子调用边界测试";
        m_descriptor.release.version = "1.0.0";
        m_descriptor.release.packageDigest.assign(64, 'a');
        m_descriptor.operations = {
            {"run",
             {"test.input", 1, execution_contract::PayloadEncoding::kJson},
             {"test.output", 1, execution_contract::PayloadEncoding::kJson},
             PluginOperationKind::kWorkflow}
        };
        ASSERT_TRUE(m_plugins.Start());
        ASSERT_TRUE(m_directory
                        .ReplaceVerified(test::EnabledRegistration(
                            node_execution::RegisterPluginCommand{m_pluginId, "127.0.0.1:9999", m_descriptor, "测试"}
                        ))
                        .IsSuccess());
        m_tasks.ConfigureTasks(
            m_nodeId, [this] { return m_controlId; },
            [](execution_contract::ExecutionAuthorization&) -> std::optional<ExecutionOutcome> { return std::nullopt; }
        );
        ASSERT_TRUE(m_tasks.Start());
        m_taskId = GenerateUuidV4();
        execution_contract::BoundExecution invocation;
        auto call = Invocation();
        invocation.target = std::move(call.target);
        invocation.request = std::move(call.request);
        invocation.remainingTimeoutMs = call.remainingTimeoutMs;
        invocation.maxResultBytes = call.maxResultBytes;
        invocation.binding.taskId = m_taskId;
        invocation.binding.rootTaskId = m_taskId;
        invocation.binding.nodeInstanceId = m_nodeId;
        invocation.binding.controlInstanceId = m_controlId;
        invocation.binding.pluginInstanceId = m_pluginId;
        m_metadata = test::Authorization(invocation);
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
    execution_contract::ChildInvocation Invocation()
    {
        execution_contract::ChildInvocation invocation;
        invocation.target = {
            m_descriptor.release.pluginId, m_descriptor.release.version, m_descriptor.release.packageDigest
        };
        invocation.request.requestId = GenerateUuidV4();
        invocation.request.operation = "run";
        invocation.request.input = {"test.input", 1, execution_contract::PayloadEncoding::kJson, {}};
        invocation.callerTaskId = m_taskId;
        invocation.requesterInstanceId = m_pluginId;
        invocation.remainingTimeoutMs = 2000;
        return invocation;
    }
    PluginPublication m_descriptor;
    std::string m_nodeId = GenerateUuidV4();
    std::string m_controlId = GenerateUuidV4();
    std::string m_pluginId = GenerateUuidV4();
    std::string m_taskId;
    execution_contract::ExecutionAuthorization m_metadata;
    execution_contract::ExecutionDone m_parentDone;
    PluginDirectory m_directory;
    PluginService m_plugins{
        {},
        m_directory,
        [this](
            node_execution::PluginTarget, execution_contract::BoundExecution, node_execution::TimePoint,
            execution_contract::ExecutionDone done
        ) { m_parentDone = std::move(done); }
    };
    NodeExecutionService m_tasks{{64}, m_plugins};
};

TEST_F(PluginInvocationRpcTest, InlineCompletionThenThrowCannotWriteReplyAgain)
{
    PluginInvocationRpc rpc(
        m_tasks, m_nodeId,
        [](execution_contract::ChildInvocation, node_execution::TimePoint, execution_contract::ExecutionDone done) {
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
    task::v6::InvokeChildRequest request;
    protocol::v6::WriteChildInvocation(Invocation(), m_nodeId, &request);
    task::v6::InvokeChildResponse response;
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
        [&calls](execution_contract::ChildInvocation, node_execution::TimePoint, execution_contract::ExecutionDone) {
            ++calls;
        },
        4096
    );
    for (const bool compute : {false, true}) {
        auto invocation = Invocation();
        if (invocation.callerTaskId.empty()) {
            FAIL() << "测试调用缺少父scope";
            return;
        }
        if (compute) {
            invocation.requesterInstanceId = GenerateUuidV4();
        } else {
            invocation.callerTaskId = GenerateUuidV4();
        }
        task::v6::InvokeChildRequest request;
        protocol::v6::WriteChildInvocation(std::move(invocation), m_nodeId, &request);
        task::v6::InvokeChildResponse response;
        brpc::Controller controller;
        rpc.InvokeChild(&controller, &request, &response, nullptr);
        EXPECT_TRUE(response.execution().has_error());
    }
    EXPECT_EQ(calls.load(), 0);
}

TEST_F(PluginInvocationRpcTest, ZeroByteCallAndCancelledCompletionTailRemainTracked)
{
    std::promise<execution_contract::ExecutionDone> entered;
    auto pending = entered.get_future();
    PluginInvocationRpc rpc(
        m_tasks, m_nodeId,
        [&entered](
            execution_contract::ChildInvocation invocation, node_execution::TimePoint,
            execution_contract::ExecutionDone done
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
        [&completionEntered, released](execution_contract::ExecutionOutcome) {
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
    EXPECT_FALSE(m_tasks.AuthorizeExecution(first));
    auto duplicate = m_metadata;
    EXPECT_TRUE(m_tasks.AuthorizeExecution(duplicate));
}

TEST_F(PluginInvocationRpcTest, ChangedSelectionCannotClaimExecution)
{
    const std::vector<std::function<void(execution_contract::ExecutionAuthorization&)>> changes{
        [](auto& invocation) { invocation.requesterInstanceId = GenerateUuidV4(); },
        [](auto& invocation) { invocation.binding.nodeInstanceId = GenerateUuidV4(); },
        [](auto& invocation) { invocation.binding.controlInstanceId = GenerateUuidV4(); },
        [](auto& invocation) { invocation.binding.pluginInstanceId = GenerateUuidV4(); },
        [](auto& invocation) { invocation.binding.rootTaskId = GenerateUuidV4(); },
        [](auto& invocation) { invocation.selection.release.pluginId = "test.other"; },
        [](auto& invocation) { invocation.selection.release.version = "2.0.0"; },
        [](auto& invocation) { invocation.selection.release.packageDigest.assign(64, 'b'); },
        [](auto& invocation) { invocation.selection.operation = "other"; },
        [](auto& invocation) {
            invocation.selection.input = {
                "test.other", invocation.selection.input.version, invocation.selection.input.encoding
            };
        },
        [](auto& invocation) {
            invocation.selection.input = {
                invocation.selection.input.id, invocation.selection.input.version + 1,
                invocation.selection.input.encoding
            };
        },
        [](auto& invocation) {
            invocation.selection.input = {
                invocation.selection.input.id, invocation.selection.input.version,
                execution_contract::PayloadEncoding::kProtobuf
            };
        },
    };
    for (const auto& change : changes) {
        auto changed = m_metadata;
        change(changed);
        EXPECT_TRUE(m_tasks.AuthorizeExecution(changed));
    }
    auto unchanged = m_metadata;
    EXPECT_FALSE(m_tasks.AuthorizeExecution(unchanged));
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
    PluginPublication descriptor;
    descriptor.release.pluginId = "test.monitor";
    descriptor.metadata.displayName = "退出收敛测试";
    descriptor.release.version = "1.0.0";
    descriptor.release.packageDigest.assign(64, 'a');
    descriptor.limits.maxQueued = 128;
    descriptor.operations = {{"run", {"test.input", 1}, {"test.output", 1}, PluginOperationKind::kWorkflow}};
    ASSERT_TRUE(directory
                    .ReplaceVerified(test::EnabledRegistration(
                        node_execution::RegisterPluginCommand{pluginId, "127.0.0.1:9998", descriptor, "测试"}
                    ))
                    .IsSuccess());
    std::vector<execution_contract::ExecutionDone> calls;
    PluginService plugins(
        {}, directory,
        [&calls](
            node_execution::PluginTarget, execution_contract::BoundExecution, node_execution::TimePoint,
            execution_contract::ExecutionDone done
        ) { calls.push_back(std::move(done)); }
    );
    ASSERT_TRUE(plugins.Start());
    NodeExecutionService tasks({128}, plugins);
    const auto nodeId = GenerateUuidV4();
    const auto controlId = GenerateUuidV4();
    tasks.ConfigureTasks(
        nodeId, [controlId] { return controlId; },
        [](execution_contract::ExecutionAuthorization&) -> std::optional<ExecutionOutcome> { return std::nullopt; }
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
        execution_contract::BoundExecution invocation;
        invocation.target = {descriptor.release.pluginId, descriptor.release.version, descriptor.release.packageDigest};
        invocation.request = {
            GenerateUuidV4(), "run", {"test.input", 1, execution_contract::PayloadEncoding::kJson, {}}
        };
        invocation.binding.taskId = std::string{rootId};
        invocation.binding.pluginInstanceId = pluginId;
        invocation.binding.rootTaskId = rootId;
        invocation.binding.controlInstanceId = controlId;
        invocation.binding.nodeInstanceId = nodeId;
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
