#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <future>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>

#include <brpc/closure_guard.h>
#include <brpc/server.h>
#include <gtest/gtest.h>

#include "infra/identity/Uuid.h"
#include "platform/node/TaskControlRpcBinding.h"
#include "plugins/framework/execution/PluginTaskRpcBinding.h"
#include "support/InvocationTestSupport.h"
#include "task_control_v10.pb.h"
#include "task_execution.pb.h"
#include "task_lifecycle.pb.h"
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

class TaskService final : public task::v10::TaskControlService,
                          public task::v10::PluginTaskService,
                          public workflow::v10::WorkflowService,
                          public execution::v10::ExecutionReportService
{
public:
    explicit TaskService(ControlState& state)
        : m_state(state)
    {
    }
    ~TaskService() override
    {
        m_rejections.Close();
        EXPECT_TRUE(m_rejections.WaitDrained(1s));
    }
    void InvokeChildStream(
        google::protobuf::RpcController* raw, const workflow::v10::ChildTaskHeader* request,
        workflow::v10::ChildTaskResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        m_state.Receive(ControlState::BlockedMethod::kInvoke, request->expected_instance_id());
        m_rejections.AcceptRejected(*static_cast<brpc::Controller*>(raw), std::chrono::steady_clock::now() + 1s);

        response->mutable_error()->set_code(execution::v10::ExecutionError::INVALID_ARGUMENT);
        response->mutable_error()->set_fact(execution::v10::ExecutionError::NOT_STARTED);
    }
    void ConfirmTaskBinding(
        google::protobuf::RpcController*, const task::v10::BoundTaskHeader* request,
        task::v10::BoundTaskResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        m_state.Receive(ControlState::BlockedMethod::kAuthorize, request->binding().control_instance_id());
        response->set_remaining_timeout(request->call().remaining_timeout() / 2);
    }
    void ClaimExecution(
        google::protobuf::RpcController*, const task::v10::BoundTaskHeader* request,
        task::v10::BoundTaskResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        m_state.Receive(ControlState::BlockedMethod::kAuthorize, request->binding().node_instance_id());
        response->set_remaining_timeout(request->call().remaining_timeout() / 2);
    }
    void ReportExecutionState(
        google::protobuf::RpcController*, const execution::v10::ExecutionStateReport* request,
        execution::v10::ExecutionControlResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        m_state.Receive(ControlState::BlockedMethod::kReport, request->expected_instance_id());

        response->set_accepted(true);
    }
    void CancelChild(
        google::protobuf::RpcController*, const workflow::v10::CancelChildRequest* request,
        execution::v10::ExecutionControlResponse* response, google::protobuf::Closure* done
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
            confirmation = static_cast<task::v10::TaskControlService*>(m_service.get());
        } else {
            confirmation = static_cast<task::v10::PluginTaskService*>(m_service.get());
        }
        ASSERT_EQ(m_server.AddService(confirmation, brpc::SERVER_DOESNT_OWN_SERVICE), 0);
        ASSERT_EQ(
            m_server.AddService(
                static_cast<workflow::v10::WorkflowService*>(m_service.get()), brpc::SERVER_DOESNT_OWN_SERVICE
            ),
            0
        );
        ASSERT_EQ(
            m_server.AddService(
                static_cast<execution::v10::ExecutionReportService*>(m_service.get()), brpc::SERVER_DOESNT_OWN_SERVICE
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
            EXPECT_TRUE(m_client->WaitDrained(1s));
        }
        m_server.Stop(0);
        m_server.Join();
        m_streams->Close();
        EXPECT_TRUE(m_streams->WaitDrained(1s));
        m_streams.reset();
        std::filesystem::remove_all(m_directory);
    }
    std::optional<execution_contract::ExecutionOutcome> Confirm(execution_contract::ExecutionAuthorization& metadata)
    {
        if (GetParam() == TaskBindingRole::kControl) {
            return m_client->ConfirmTaskBinding(metadata, m_expectedId);
        }
        return m_client->ClaimExecution(metadata, m_expectedId);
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
};

TEST_P(TaskInvocationClientTest, KeepsFinalReportsAndCancellationAfterClosingInvocations)
{
    m_client->CloseInvocations();
    EXPECT_TRUE(m_client->Report(Report(), m_expectedId));
    EXPECT_TRUE(m_client->CancelChild(m_taskId, "child", m_expectedId));
    EXPECT_EQ(m_state.requests, 2U);
    EXPECT_EQ(m_state.expectedChildId, "child");
    EXPECT_EQ(m_state.expectedInstanceId, m_expectedId);
    execution_contract::BoundExecution invocation;
    invocation.target = {"test.model", "1.0", std::string(64, 'a')};
    invocation.request = {"request", "solve", execution_contract::PayloadEncoding::kJson, "{}"};
    invocation.binding.taskId = m_taskId;
    invocation.binding.rootTaskId = m_taskId;
    if (GetParam() == TaskBindingRole::kControl) {
        invocation.binding.nodeInstanceId = m_senderId;
    } else {
        invocation.binding.nodeInstanceId = m_expectedId;
    }
    invocation.binding.controlInstanceId = m_expectedId;
    invocation.binding.pluginInstanceId = m_senderId;
    auto metadata = test::Authorization(invocation);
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
    execution_contract::BoundExecution invocation;
    invocation.target = {"test.model", "1.0", std::string(64, 'a')};
    invocation.request = {"request", "solve", execution_contract::PayloadEncoding::kJson, "{}"};
    auto child = test::Child(test::CloneInvocation(invocation));
    child.callerTaskId = m_taskId;
    auto completion = std::make_shared<std::promise<TaskOutcome>>();
    auto result = completion->get_future();
    const execution_contract::ChildCallMetadata childMetadata{
        {dcp::PluginOperationRef{child.target.pluginId, child.request.operation}, child.request.requestId,
         child.request.inputData.size(), child.remainingTimeout, child.maxResultSize, child.request.inputEncoding},
        m_taskId,
        m_expectedId,
        m_senderId,
        m_senderId,
        m_expectedId
    };
    m_client->InvokeTaskAsync(
        childMetadata, payload::Payload(std::move(child.request.inputData)), std::chrono::steady_clock::now() + 5s,
        *m_streams, {}, [completion](TaskOutcome outcome) { completion->set_value(std::move(outcome)); }, m_expectedId
    );
    ASSERT_EQ(result.wait_for(1s), std::future_status::ready);
    const auto outcome = result.get();
    EXPECT_EQ(outcome.Code(), execution_contract::ExecutionCode::kInvalidArgument);
    EXPECT_TRUE(outcome.WasNotStarted());
    invocation.binding.taskId = m_taskId;
    invocation.binding.rootTaskId = m_taskId;
    if (GetParam() == TaskBindingRole::kControl) {
        invocation.binding.nodeInstanceId = m_senderId;
    } else {
        invocation.binding.nodeInstanceId = m_expectedId;
    }
    invocation.binding.controlInstanceId = m_expectedId;
    invocation.binding.pluginInstanceId = m_senderId;
    invocation.remainingTimeout = 5000;
    auto metadata = test::Authorization(invocation);
    EXPECT_FALSE(Confirm(metadata));
    EXPECT_GT(metadata.remainingTimeout, 0U);
    EXPECT_LE(metadata.remainingTimeout, 2500U);
    EXPECT_EQ(m_state.requests, 2U);
    EXPECT_EQ(m_state.expectedInstanceId, m_expectedId);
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
    const execution_contract::ChildCallMetadata metadata{
        {{{"test.model", "1.0", std::string(64, 'a')}, "solve"}, GenerateUuidV4(), 0, 1000, 1024, PayloadEncoding::kJson
        },
        m_taskId,
        m_expectedId,
        m_senderId,
        m_senderId,
        m_expectedId
    };
    std::atomic<int> completions{0};
    auto code = execution_contract::ExecutionCode::kSucceeded;
    EXPECT_NO_THROW(m_client->InvokeTaskAsync(
        metadata, payload::Payload(std::string{}), std::chrono::steady_clock::now() + 1s, *m_streams, {},
        [&](TaskOutcome outcome) {
            ++completions;
            code = outcome.Code();
            throw std::runtime_error("测试业务完成通知异常");
        },
        m_expectedId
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
