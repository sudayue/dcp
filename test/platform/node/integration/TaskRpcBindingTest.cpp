#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <future>
#include <memory>
#include <mutex>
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
#include "task_control_v9.pb.h"
#include "task_v9.pb.h"
#include "transport/TaskInvocationClient.h"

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

template <typename Service>
class TaskService final : public Service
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
        google::protobuf::RpcController* raw, const task_stream::v9::TaskStreamOpenRequest* request,
        task_stream::v9::TaskStreamOpenResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        m_state.Receive(ControlState::BlockedMethod::kInvoke, request->child().expected_instance_id());
        m_rejections.AcceptRejected(*static_cast<brpc::Controller*>(raw), std::chrono::steady_clock::now() + 1s);
        response->set_protocol_version(9);
        response->set_accepted(false);
        response->mutable_error()->set_code(execution::v9::ExecutionError::INVALID_ARGUMENT);
        response->mutable_error()->set_execution_not_started(true);
    }
    void AuthorizeExecution(
        google::protobuf::RpcController*, const task::v9::AuthorizeExecutionRequest* request,
        task::v9::AuthorizeExecutionResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        m_state.Receive(ControlState::BlockedMethod::kAuthorize, request->expected_instance_id());
        response->set_protocol_version(9);
        response->set_authorized(true);
        response->set_remaining_timeout_ms(request->remaining_timeout_ms() / 2);
    }
    void ReportExecutionState(
        google::protobuf::RpcController*, const execution::v9::ExecutionStateReport* request,
        execution::v9::ExecutionControlResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        m_state.Receive(ControlState::BlockedMethod::kReport, request->expected_instance_id());
        response->set_protocol_version(9);
        response->set_accepted(true);
    }
    void CancelChild(
        google::protobuf::RpcController*, const task::v9::CancelChildRequest* request,
        execution::v9::ExecutionControlResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        m_state.Receive(
            ControlState::BlockedMethod::kCancel, request->expected_instance_id(), request->child_request_id()
        );
        response->set_protocol_version(9);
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
        if (GetParam() == TaskBindingRole::kControl) {
            m_service = std::make_unique<TaskService<task::v9::TaskControlService>>(m_state);
        } else {
            m_service = std::make_unique<TaskService<task::v9::TaskInvocationService>>(m_state);
        }
        ASSERT_EQ(m_server.AddService(m_service.get(), brpc::SERVER_DOESNT_OWN_SERVICE), 0);
        ASSERT_EQ(m_server.Start("127.0.0.1:0", nullptr), 0);
        m_client = std::make_unique<TaskInvocationClient>(
            "127.0.0.1:" + std::to_string(m_server.listen_address().port),
            GetParam() == TaskBindingRole::kControl ? BindTaskControlRpc() : plugin::BindPluginTaskRpc(), m_senderId
        );
        m_taskId = GenerateUuidV4();
        m_directory = std::filesystem::temp_directory_path() / ("dcp-binding-stream-" + GenerateUuidV4());
        storage::FileStoreOptions options;
        options.directory = m_directory;
        options.minFreeBytes = 0;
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
    std::unique_ptr<google::protobuf::Service> m_service;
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
    invocation.request = {"request", "solve", {execution_contract::PayloadEncoding::kJson, "{}"}};
    invocation.binding.taskId = m_taskId;
    invocation.binding.rootTaskId = m_taskId;
    invocation.binding.nodeInstanceId = m_expectedId;
    invocation.binding.controlInstanceId = m_expectedId;
    invocation.binding.pluginInstanceId = m_senderId;
    auto metadata = test::Authorization(invocation);
    const auto failure = m_client->AuthorizeExecution(metadata, m_expectedId);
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
    invocation.request = {"request", "solve", {execution_contract::PayloadEncoding::kJson, "{}"}};
    auto child = test::Child(test::CloneInvocation(invocation));
    child.callerTaskId = m_taskId;
    auto completion = std::make_shared<std::promise<TaskOutcome>>();
    auto result = completion->get_future();
    const execution_contract::ChildCallMetadata childMetadata{
        {execution_contract::MakePluginSelection(child), child.request.requestId, child.request.input.ByteSize(),
         child.remainingTimeoutMs, child.maxResultBytes, child.request.input.Encoding()},
        m_taskId,
        m_expectedId,
        m_senderId,
        m_senderId,
        m_expectedId
    };
    m_client->InvokeTaskAsync(
        childMetadata, payload::Payload(std::move(child.request.input).TakeBytes()),
        std::chrono::steady_clock::now() + 5s, *m_streams, {},
        [completion](TaskOutcome outcome) { completion->set_value(std::move(outcome)); }, m_expectedId
    );
    ASSERT_EQ(result.wait_for(1s), std::future_status::ready);
    const auto outcome = result.get();
    EXPECT_EQ(outcome.Code(), execution_contract::ExecutionCode::kInvalidArgument);
    EXPECT_TRUE(outcome.WasNotStarted());
    invocation.binding.taskId = m_taskId;
    invocation.binding.rootTaskId = m_taskId;
    invocation.binding.nodeInstanceId = m_expectedId;
    invocation.binding.controlInstanceId = m_expectedId;
    invocation.binding.pluginInstanceId = m_senderId;
    invocation.remainingTimeoutMs = 5000;
    auto metadata = test::Authorization(invocation);
    EXPECT_FALSE(m_client->AuthorizeExecution(metadata, m_expectedId));
    EXPECT_GT(metadata.remainingTimeoutMs, 0U);
    EXPECT_LE(metadata.remainingTimeoutMs, 2500U);
    EXPECT_EQ(m_state.requests, 2U);
    EXPECT_EQ(m_state.expectedInstanceId, m_expectedId);
}

TEST_P(TaskInvocationClientTest, RejectsMissingWrongMessageAndMixedServiceBindings)
{
    const auto binding = GetParam() == TaskBindingRole::kControl ? BindTaskControlRpc() : plugin::BindPluginTaskRpc();
    auto missing = binding;
    missing.authorizeExecution = nullptr;
    EXPECT_THROW(TaskInvocationClient("127.0.0.1:1", std::move(missing), m_senderId), std::invalid_argument);
    auto wrongMessage = binding;
    wrongMessage.invokeChildStream = binding.reportExecutionState;
    EXPECT_THROW(TaskInvocationClient("127.0.0.1:1", std::move(wrongMessage), m_senderId), std::invalid_argument);
    auto mixed = binding;
    mixed.cancelChild = GetParam() == TaskBindingRole::kControl ? plugin::BindPluginTaskRpc().cancelChild
                                                                : BindTaskControlRpc().cancelChild;
    EXPECT_THROW(TaskInvocationClient("127.0.0.1:1", std::move(mixed), m_senderId), std::invalid_argument);
}

INSTANTIATE_TEST_SUITE_P(
    LocalAndControl, TaskInvocationClientTest, ::testing::Values(TaskBindingRole::kPlugin, TaskBindingRole::kControl)
);
}  // namespace
}  // namespace dcp
