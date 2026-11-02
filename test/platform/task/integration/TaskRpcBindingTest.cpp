#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <future>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>

#include <brpc/closure_guard.h>
#include <brpc/server.h>
#include <gtest/gtest.h>

#include "infra/identity/Uuid.h"
#include "platform/task/TaskControlRpcBinding.h"
#include "plugins/framework/delivery/PluginTaskRpcBinding.h"
#include "support/InvocationTestSupport.h"
#include "support/ScopeExit.h"
#include "task_control.pb.h"
#include "task_execution.pb.h"
#include "task_lifecycle.pb.h"
#include "transport/TaskExecution.h"
#include "transport/TaskInvocationClient.h"
#include "workflow.pb.h"

namespace dcp {
namespace {
enum class TaskBindingRole
{
    kPlugin,
    kControl
};
using namespace std::chrono_literals;

struct ControlState
{
    enum class BlockedMethod
    {
        kNone,
        kInvoke,
        kAuthorize,
        kReport,
        kCancel,
    };
    std::mutex mutex;
    std::condition_variable condition;
    BlockedMethod blocked = BlockedMethod::kNone;
    bool entered = false;
    bool released = false;
    std::string expectedInstanceId;
    std::string expectedChildId;
    std::size_t requests = 0;
    std::chrono::milliseconds authorizationDelay{0};
    std::optional<std::uint64_t> authorizationRemaining;
    bool rejectClaim = false;
    std::string requesterInstanceId;
    execution_contract::ExecutionReference caller;
    std::uint64_t childRemaining = 0;

    void Receive(BlockedMethod method, std::string instanceId, std::string childId = {})
    {
        std::unique_lock<std::mutex> lock(mutex);
        ++requests;
        expectedInstanceId = std::move(instanceId);
        expectedChildId = std::move(childId);
        if (blocked == method) {
            entered = true;
            condition.notify_all();
            condition.wait(lock, [this] { return released; });
        }
    }
    bool WaitEntered()
    {
        std::unique_lock<std::mutex> lock(mutex);
        return condition.wait_for(lock, 1s, [this] { return entered; });
    }
    void Release()
    {
        std::lock_guard<std::mutex> lock(mutex);
        released = true;
        condition.notify_all();
    }
};

class TaskService final : public dcp::task::TaskControlService,
                          public dcp::task::PluginTaskService,
                          public dcp::workflow::WorkflowService,
                          public dcp::execution::ExecutionReportService
{
public:
    explicit TaskService(ControlState& state)
        : m_state(state)
    {
    }
    ~TaskService() override
    {
        m_rejections.Close();
        test::RequireTestDrain(m_rejections.WaitDrained(1s), "任务RPC拒绝流");
    }
    void InvokeChildStream(
        google::protobuf::RpcController* raw, const dcp::workflow::ChildTaskHeader* request,
        dcp::workflow::ChildTaskResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        {
            std::lock_guard<std::mutex> lock(m_state.mutex);
            m_state.requesterInstanceId = request->requester_instance_id();
            m_state.caller = {
                request->caller_task_id(), request->caller_plugin_instance_id(), request->caller_node_instance_id()
            };
            m_state.childRemaining = request->remaining_timeout();
        }
        m_state.Receive(ControlState::BlockedMethod::kInvoke, request->expected_instance_id(), request->request_id());
        m_rejections.AcceptRejected(*static_cast<brpc::Controller*>(raw), std::chrono::steady_clock::now() + 1s);

        response->mutable_error()->set_code(dcp::execution::ExecutionError::INVALID_ARGUMENT);
        response->mutable_error()->set_fact(dcp::execution::ExecutionError::NOT_STARTED);
    }
    void ConfirmTaskBinding(
        google::protobuf::RpcController*, const dcp::task::TaskAssignment* request,
        dcp::task::BoundTaskResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        m_state.Receive(ControlState::BlockedMethod::kAuthorize, request->binding().control_instance_id());
        std::this_thread::sleep_for(m_state.authorizationDelay);
        response->set_remaining_timeout(m_state.authorizationRemaining.value_or(request->remaining_timeout() / 2));
    }
    void ClaimExecution(
        google::protobuf::RpcController*, const dcp::task::TaskReference* request,
        dcp::task::BoundTaskResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        m_state.Receive(ControlState::BlockedMethod::kAuthorize, request->expected_node_instance_id());
        if (m_state.rejectClaim) {
            response->mutable_error()->set_code(dcp::execution::ExecutionError::NOT_FOUND);
            response->mutable_error()->set_fact(dcp::execution::ExecutionError::NOT_STARTED);
            return;
        }
        std::this_thread::sleep_for(m_state.authorizationDelay);
        response->set_remaining_timeout(m_state.authorizationRemaining.value_or(2000));
    }
    void ReportExecutionState(
        google::protobuf::RpcController*, const dcp::execution::ExecutionStateReport* request,
        dcp::execution::ExecutionControlResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        m_state.Receive(ControlState::BlockedMethod::kReport, request->expected_instance_id());

        response->set_accepted(true);
    }
    void CancelChild(
        google::protobuf::RpcController*, const dcp::workflow::CancelChildRequest* request,
        dcp::execution::ExecutionControlResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        m_state.Receive(
            ControlState::BlockedMethod::kCancel, request->expected_instance_id(), request->child_request_id()
        );

        response->set_accepted(true);
    }

private:
    TaskRelay m_rejections;
    ControlState& m_state;
};

class TaskInvocationClientTest : public ::testing::TestWithParam<TaskBindingRole>
{
protected:
    void SetUp() override
    {
        m_service = std::make_unique<TaskService>(m_state);
        google::protobuf::Service* confirmation = nullptr;
        if (GetParam() == TaskBindingRole::kControl) {
            confirmation = static_cast<dcp::task::TaskControlService*>(m_service.get());
        } else {
            confirmation = static_cast<dcp::task::PluginTaskService*>(m_service.get());
        }
        ASSERT_EQ(m_server.AddService(confirmation, brpc::SERVER_DOESNT_OWN_SERVICE), 0);
        ASSERT_EQ(
            m_server.AddService(
                static_cast<dcp::workflow::WorkflowService*>(m_service.get()), brpc::SERVER_DOESNT_OWN_SERVICE
            ),
            0
        );
        ASSERT_EQ(
            m_server.AddService(
                static_cast<dcp::execution::ExecutionReportService*>(m_service.get()), brpc::SERVER_DOESNT_OWN_SERVICE
            ),
            0
        );
        ASSERT_EQ(m_server.Start("127.0.0.1:0", nullptr), 0);
        m_client = std::make_unique<TaskInvocationClient>(
            "127.0.0.1:" + std::to_string(m_server.listen_address().port),
            GetParam() == TaskBindingRole::kControl ? BindTaskControlRpc() : plugin::BindPluginTaskRpc(), m_senderId
        );
        m_taskId = GenerateUuidV4();
        m_directory = std::filesystem::temp_directory_path() / ("dcp-binding-stream-" + GenerateUuidV4());
        storage::FileStoreOptions options;
        options.directory = m_directory;
        options.minFreeSize = 0;
        m_streams = std::make_unique<TaskStream>(TaskStreamOptions{std::make_shared<storage::FileStore>(options)});
    }
    void TearDown() override
    {
        m_state.Release();
        if (m_client) {
            m_client->Close();
            test::RequireTestDrain(m_client->WaitDrained(1s), "任务RPC客户端");
        }
        m_server.Stop(0);
        m_server.Join();
        if (m_streams) {
            m_streams->Close();
            test::RequireTestDrain(m_streams->WaitDrained(1s), "任务RPC来源流");
            m_streams.reset();
        }
        if (!m_directory.empty()) {
            std::error_code error;
            std::filesystem::remove_all(m_directory, error);
            EXPECT_FALSE(error) << error.message();
        }
    }
    std::optional<execution_contract::ExecutionOutcome> Confirm(execution_contract::ExecutionAssignment& metadata)
    {
        if (GetParam() == TaskBindingRole::kControl) {
            return m_client->ConfirmTaskBinding(metadata, m_deadline);
        }
        return m_client->ClaimExecution(
            {metadata.binding.taskId, metadata.binding.pluginInstanceId, metadata.binding.nodeInstanceId}, m_deadline
        );
    }
    execution_contract::ExecutionAssignment Metadata() const
    {
        const auto nodeInstanceId = GetParam() == TaskBindingRole::kControl ? m_senderId : m_expectedId;
        return {
            {{"test.model", "1.0"}, "solve"},
            {m_taskId, m_taskId, m_expectedId, nodeInstanceId, m_senderId},
            "request",
            PayloadEncoding::kJson
        };
    }
    execution_contract::ExecutionState Report() const
    {
        return {
            m_taskId,
            execution_contract::ExecutionPhase::kDrained,
            execution_contract::ExecutionCode::kSucceeded,
            {},
            {}
        };
    }
    ControlState m_state;
    std::unique_ptr<TaskService> m_service;
    brpc::Server m_server;
    std::unique_ptr<TaskInvocationClient> m_client;
    std::filesystem::path m_directory;
    std::unique_ptr<TaskStream> m_streams;
    std::string m_taskId;
    std::string m_senderId = GenerateUuidV4();
    std::string m_expectedId = GenerateUuidV4();
    std::chrono::steady_clock::time_point m_deadline = std::chrono::steady_clock::now() + 5s;
};

TEST_P(TaskInvocationClientTest, KeepsFinalReportsAndCancellationAfterClosingInvocations)
{
    m_client->CloseInvocations();
    EXPECT_TRUE(m_client->Report(Report(), m_expectedId));
    EXPECT_TRUE(m_client->CancelChild(m_taskId, "child", m_expectedId));
    EXPECT_EQ(m_state.requests, 2U);
    EXPECT_EQ(m_state.expectedChildId, "child");
    EXPECT_EQ(m_state.expectedInstanceId, m_expectedId);
    dcp::BoundExecution invocation;
    invocation.assignment.selection.release = {"test.model", "1.0"};
    invocation.assignment.requestId = "request";
    invocation.assignment.selectedOutputEncoding = PayloadEncoding::kJson;
    invocation.assignment.selection.operation = "solve";
    invocation.input = payload::Payload("{}");
    invocation.assignment.binding.taskId = m_taskId;
    invocation.assignment.binding.rootTaskId = m_taskId;
    if (GetParam() == TaskBindingRole::kControl) {
        invocation.assignment.binding.nodeInstanceId = m_senderId;
    } else {
        invocation.assignment.binding.nodeInstanceId = m_expectedId;
    }
    invocation.assignment.binding.controlInstanceId = m_expectedId;
    invocation.assignment.binding.pluginInstanceId = m_senderId;
    auto metadata = test::Assignment(invocation);
    const auto failure = Confirm(metadata);
    EXPECT_TRUE(failure);
    if (failure) {
        EXPECT_EQ(failure->Code(), execution_contract::ExecutionCode::kUnavailable);
    }
    EXPECT_EQ(m_client->ActiveCalls(), 0U);
    m_client->Close();
    EXPECT_FALSE(m_client->Report(Report(), m_expectedId));
    EXPECT_FALSE(m_client->CancelChild(m_taskId, "child", m_expectedId));
    EXPECT_EQ(m_state.requests, 2U);
}

TEST_P(TaskInvocationClientTest, WaitsForBlockedReportTailWhileInvocationsAreClosed)
{
    m_state.blocked = ControlState::BlockedMethod::kReport;
    bool accepted = false;
    std::thread reporter([&] { accepted = m_client->Report(Report(), m_expectedId); });
    const bool entered = m_state.WaitEntered();
    EXPECT_TRUE(entered);
    if (entered) {
        EXPECT_EQ(m_client->ActiveCalls(), 1U);
        m_client->CloseInvocations();
        EXPECT_FALSE(m_client->WaitDrained(1ms));
    }
    m_state.Release();
    reporter.join();
    EXPECT_TRUE(accepted);
    EXPECT_TRUE(m_client->WaitDrained(1s));
}

TEST_P(TaskInvocationClientTest, WaitsForBlockedCancellationTail)
{
    m_state.blocked = ControlState::BlockedMethod::kCancel;
    bool accepted = false;
    std::thread cancellation([&] { accepted = m_client->CancelChild(m_taskId, "child", m_expectedId); });
    const bool entered = m_state.WaitEntered();
    EXPECT_TRUE(entered);
    if (entered) {
        EXPECT_EQ(m_client->ActiveCalls(), 1U);
        EXPECT_FALSE(m_client->WaitDrained(1ms));
    }
    m_state.Release();
    cancellation.join();
    EXPECT_TRUE(accepted);
    EXPECT_TRUE(m_client->WaitDrained(1s));
}

TEST_P(TaskInvocationClientTest, DispatchesInvocationAndAuthorizationWithExactRoleIdentity)
{
    dcp::BoundExecution invocation;
    invocation.assignment.selection.release = {"test.model", "1.0"};
    invocation.assignment.requestId = "request";
    invocation.assignment.selectedOutputEncoding = PayloadEncoding::kJson;
    invocation.assignment.selection.operation = "solve";
    invocation.input = payload::Payload("{}");
    invocation.deadline = std::chrono::steady_clock::now() + 5s;
    auto child = test::Child(test::CloneInvocation(invocation));
    child.metadata.caller.taskId = m_taskId;
    auto completion = std::make_shared<std::promise<TaskOutcome>>();
    auto result = completion->get_future();
    auto childMetadata = child.metadata;
    childMetadata.caller = {m_taskId, m_senderId, m_expectedId};
    childMetadata.controlInstanceId = m_expectedId;
    childMetadata.request.deadline = std::chrono::steady_clock::now() + 5s;
    m_client->InvokeTaskAsync(childMetadata, std::move(child.input), *m_streams, {}, [completion](TaskOutcome outcome) {
        completion->set_value(std::move(outcome));
    });
    ASSERT_EQ(result.wait_for(1s), std::future_status::ready);
    const auto outcome = result.get();
    EXPECT_EQ(outcome.Code(), execution_contract::ExecutionCode::kInvalidArgument);
    EXPECT_TRUE(outcome.WasNotStarted());
    invocation.assignment.binding.taskId = m_taskId;
    invocation.assignment.binding.rootTaskId = m_taskId;
    if (GetParam() == TaskBindingRole::kControl) {
        invocation.assignment.binding.nodeInstanceId = m_senderId;
    } else {
        invocation.assignment.binding.nodeInstanceId = m_expectedId;
    }
    invocation.assignment.binding.controlInstanceId = m_expectedId;
    invocation.assignment.binding.pluginInstanceId = m_senderId;
    invocation.deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(5000);
    auto metadata = test::Assignment(invocation);
    EXPECT_FALSE(Confirm(metadata));
    EXPECT_GT(m_deadline, std::chrono::steady_clock::now());
    EXPECT_LE(m_deadline, std::chrono::steady_clock::now() + 2500ms);
    EXPECT_EQ(m_state.requests, 2U);
    EXPECT_EQ(m_state.expectedInstanceId, m_expectedId);
}

TEST_P(TaskInvocationClientTest, AuthorizationChargesRpcTimeOnceAndRetainsTheRemainingWindow)
{
    m_state.authorizationDelay = 100ms;
    m_state.authorizationRemaining = 1000;
    auto metadata = Metadata();
    const auto startedAt = std::chrono::steady_clock::now();
    m_deadline = startedAt + 3s;
    const auto failure = Confirm(metadata);
    EXPECT_FALSE(failure);
    // 客户端实际发起不早于startedAt；若重复扣100ms，本断言即使RPC仍未超时也会失败。
    EXPECT_GE(m_deadline, startedAt + 1000ms);
    EXPECT_LE(m_deadline, std::chrono::steady_clock::now() + 1000ms);
    EXPECT_GT(m_deadline, std::chrono::steady_clock::now());
    EXPECT_EQ(m_state.requests, 1U);
    EXPECT_EQ(m_client->ActiveCalls(), 0U);
}

TEST_P(TaskInvocationClientTest, ChildDispatchKeepsLocalValuesAndTheFixedRequesterIdentity)
{
    const auto parentPlugin = GenerateUuidV4();
    TaskStreamChildRequest child{
        {"子请求 1", 0, 1, 0, std::chrono::steady_clock::now() + 1500ms},
        {"test.model", "solve"},
        {m_taskId, parentPlugin, m_expectedId},
        m_expectedId
    };
    auto completed = std::make_shared<std::promise<TaskOutcome>>();
    auto result = completed->get_future();
    m_client->InvokeTaskAsync(child, payload::Payload("x"), *m_streams, {}, [completed](TaskOutcome outcome) {
        completed->set_value(std::move(outcome));
    });
    ASSERT_EQ(result.wait_for(1s), std::future_status::ready);
    EXPECT_EQ(result.get().Code(), execution_contract::ExecutionCode::kInvalidArgument);
    EXPECT_EQ(m_state.requests, 1U);
    EXPECT_EQ(m_state.requesterInstanceId, m_senderId);
    EXPECT_EQ(m_state.expectedChildId, child.request.requestId);
    EXPECT_EQ(m_state.caller.taskId, m_taskId);
    EXPECT_EQ(m_state.caller.pluginInstanceId, parentPlugin);
    EXPECT_EQ(m_state.caller.nodeInstanceId, m_expectedId);
    EXPECT_GT(m_state.childRemaining, 0U);
    EXPECT_LE(m_state.childRemaining, 1500U);
}

TEST_P(TaskInvocationClientTest, ChildDispatchPreservesItsLocalInputLimitBeforeOpeningTheStream)
{
    TaskStreamChildRequest child{
        {"request", 0, 1, 0, std::chrono::steady_clock::now() + 1s},
        {"test.model", "solve"},
        {m_taskId, m_senderId, m_expectedId},
        m_expectedId
    };
    auto completed = std::make_shared<std::promise<TaskOutcome>>();
    auto result = completed->get_future();
    m_client->InvokeTaskAsync(child, payload::Payload("xx"), *m_streams, {}, [completed](TaskOutcome outcome) {
        completed->set_value(std::move(outcome));
    });
    ASSERT_EQ(result.wait_for(1s), std::future_status::ready);
    const auto outcome = result.get();
    EXPECT_EQ(outcome.Code(), execution_contract::ExecutionCode::kInvalidArgument);
    EXPECT_TRUE(outcome.WasNotStarted());
    EXPECT_TRUE(m_client->WaitDrained(1s));
    EXPECT_EQ(m_state.requests, 0U);
}

TEST_P(TaskInvocationClientTest, ClaimKeepsTheAuthoritativeRejectionForAnOpaqueExistingReference)
{
    if (GetParam() == TaskBindingRole::kControl) {
        const auto failure = m_client->ClaimExecution({"opaque-task", m_senderId, "opaque-node"}, m_deadline);
        ASSERT_TRUE(failure);
        if (!failure) {
            return;
        }
        EXPECT_EQ(failure->Code(), execution_contract::ExecutionCode::kInstanceMismatch);
        EXPECT_EQ(m_state.requests, 0U);
        return;
    }
    m_state.rejectClaim = true;
    const auto failure = m_client->ClaimExecution({"opaque-task", m_senderId, "opaque-node"}, m_deadline);
    ASSERT_TRUE(failure);
    if (!failure) {
        return;
    }
    EXPECT_EQ(failure->Code(), execution_contract::ExecutionCode::kNotFound);
    EXPECT_TRUE(failure->WasNotStarted());
    EXPECT_EQ(m_state.requests, 1U);
    EXPECT_EQ(m_state.expectedInstanceId, "opaque-node");
}

TEST_P(TaskInvocationClientTest, RemoteRemainingCannotExtendTheOriginalWindowOrOverflowTheClock)
{
    m_state.authorizationRemaining = std::numeric_limits<std::uint64_t>::max();
    auto metadata = Metadata();
    const auto originalDeadline = std::chrono::steady_clock::now() + 2s;
    m_deadline = originalDeadline;
    EXPECT_FALSE(Confirm(metadata));
    EXPECT_EQ(m_deadline, originalDeadline);
    EXPECT_EQ(m_state.requests, 1U);
}

TEST_P(TaskInvocationClientTest, RejectsAuthorizationThatHasExpiredWhileTheRpcWasInFlight)
{
    m_state.authorizationDelay = 25ms;
    m_state.authorizationRemaining = 10;
    auto metadata = Metadata();
    const auto failure = Confirm(metadata);
    if (!failure) {
        FAIL() << "授权期限耗尽后应拒绝确认";
    }
    EXPECT_EQ(failure->Code(), execution_contract::ExecutionCode::kTimeout);
    EXPECT_LE(m_deadline, std::chrono::steady_clock::now());
    EXPECT_EQ(m_state.requests, 1U);
}

TEST_P(TaskInvocationClientTest, RejectsAnExplicitlyEmptyAuthorizationWindow)
{
    m_state.authorizationRemaining = 0;
    auto metadata = Metadata();
    const auto failure = Confirm(metadata);
    if (!failure) {
        FAIL() << "授权期限耗尽后应拒绝确认";
    }
    EXPECT_EQ(failure->Code(), execution_contract::ExecutionCode::kTimeout);
    EXPECT_LE(m_deadline, std::chrono::steady_clock::now());
    EXPECT_EQ(m_client->ActiveCalls(), 0U);
}

TEST_P(TaskInvocationClientTest, RejectsMissingWrongMessageAndAmbiguousRoleBindings)
{
    const auto binding = GetParam() == TaskBindingRole::kControl ? BindTaskControlRpc() : plugin::BindPluginTaskRpc();
    auto missing = binding;
    missing.confirmTaskBinding = nullptr;
    missing.claimExecution = nullptr;
    EXPECT_THROW(TaskInvocationClient("127.0.0.1:1", std::move(missing), m_senderId), std::invalid_argument);
    auto wrongMessage = binding;
    wrongMessage.invokeChildStream = binding.reportExecutionState;
    EXPECT_THROW(TaskInvocationClient("127.0.0.1:1", std::move(wrongMessage), m_senderId), std::invalid_argument);
    auto mixed = binding;
    mixed.confirmTaskBinding = BindTaskControlRpc().confirmTaskBinding;
    mixed.claimExecution = plugin::BindPluginTaskRpc().claimExecution;
    EXPECT_THROW(TaskInvocationClient("127.0.0.1:1", std::move(mixed), m_senderId), std::invalid_argument);
}

TEST_P(TaskInvocationClientTest, InlineInitiationFailureWithThrowingCompletionNotifiesOnlyOnce)
{
    m_streams->Close();
    const TaskStreamChildRequest metadata{
        {GenerateUuidV4(), 0, 1024, 1024, std::chrono::steady_clock::now() + 1s},
        {"test.model", "solve"},
        {m_taskId, m_senderId, m_expectedId},
        m_expectedId
    };
    std::atomic<int> completions{0};
    auto code = execution_contract::ExecutionCode::kSucceeded;
    EXPECT_NO_THROW(m_client->InvokeTaskAsync(
        metadata, payload::Payload(std::string{}), *m_streams, {},
        [&](TaskOutcome outcome) {
            ++completions;
            code = outcome.Code();
            throw std::runtime_error("测试业务完成通知异常");
        }
    ));
    EXPECT_TRUE(m_client->WaitDrained(1s));
    EXPECT_TRUE(m_streams->WaitDrained(1s));
    EXPECT_EQ(completions.load(), 1);
    EXPECT_NE(code, execution_contract::ExecutionCode::kSucceeded);
    EXPECT_EQ(m_state.requests, 0U);
    EXPECT_EQ(m_client->ActiveCalls(), 0U);
}

INSTANTIATE_TEST_SUITE_P(
    LocalAndControl, TaskInvocationClientTest, ::testing::Values(TaskBindingRole::kPlugin, TaskBindingRole::kControl)
);
}  // namespace
}  // namespace dcp
