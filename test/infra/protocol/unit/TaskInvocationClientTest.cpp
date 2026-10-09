#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>

#include <brpc/closure_guard.h>
#include <brpc/server.h>
#include <gtest/gtest.h>

#include "infra/identity/Uuid.h"
#include "infra/protocol/TaskInvocationClient.h"
#include "task_v4.pb.h"

namespace dcp {
namespace {
using namespace std::chrono_literals;

struct ControlState
{
    enum class BlockedMethod
    {
        kNone,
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
    void ReportExecutionState(
        google::protobuf::RpcController*, const execution::v4::ExecutionStateReport* request,
        execution::v4::ExecutionControlResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        m_state.Receive(ControlState::BlockedMethod::kReport, request->expected_instance_id());
        response->set_protocol_version(4);
        response->set_accepted(true);
    }
    void CancelChild(
        google::protobuf::RpcController*, const task::v4::CancelChildRequest* request,
        execution::v4::ExecutionControlResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        m_state.Receive(
            ControlState::BlockedMethod::kCancel, request->expected_instance_id(), request->child_request_id()
        );
        response->set_protocol_version(4);
        response->set_accepted(true);
    }

private:
    ControlState& m_state;
};

class TaskInvocationClientTest : public ::testing::TestWithParam<TaskRpcDestination>
{
protected:
    void SetUp() override
    {
        if (GetParam() == TaskRpcDestination::kControl) {
            m_service = std::make_unique<TaskService<task::v4::TaskControlService>>(m_state);
        } else {
            m_service = std::make_unique<TaskService<task::v4::TaskInvocationService>>(m_state);
        }
        ASSERT_EQ(m_server.AddService(m_service.get(), brpc::SERVER_DOESNT_OWN_SERVICE), 0);
        ASSERT_EQ(m_server.Start("127.0.0.1:0", nullptr), 0);
        m_client = std::make_unique<TaskInvocationClient>(
            "127.0.0.1:" + std::to_string(m_server.listen_address().port), GetParam()
        );
        m_scope.rootTaskId = GenerateUuidV4();
        m_scope.taskId = m_scope.rootTaskId;
        m_scope.scopeId = GenerateUuidV4();
        m_scope.controlInstanceId = GenerateUuidV4();
        m_scope.nodeInstanceId = GenerateUuidV4();
        m_scope.pluginInstanceId = GenerateUuidV4();
        m_scope.kind = PluginOperationKind::kWorkflow;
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
    }
    execution_contract::ExecutionState Report() const
    {
        return {
            m_scope, execution_contract::ExecutionPhase::kDrained, execution_contract::ExecutionCode::kSucceeded, {}, {}
        };
    }
    ControlState m_state;
    std::unique_ptr<google::protobuf::Service> m_service;
    brpc::Server m_server;
    std::unique_ptr<TaskInvocationClient> m_client;
    execution_contract::TaskScope m_scope;
};

TEST_P(TaskInvocationClientTest, KeepsFinalReportsAndCancellationAfterClosingInvocations)
{
    m_client->CloseInvocations();
    EXPECT_TRUE(m_client->Report(Report()));
    EXPECT_TRUE(m_client->CancelChild(m_scope, "child"));
    EXPECT_EQ(m_state.requests, 2U);
    EXPECT_EQ(m_state.expectedChildId, "child");
    EXPECT_EQ(
        m_state.expectedInstanceId,
        GetParam() == TaskRpcDestination::kControl ? m_scope.controlInstanceId : m_scope.nodeInstanceId
    );
    execution_contract::ExecutionInvocation invocation;
    invocation.target = {"test.model", "1.0", std::string(64, 'a')};
    invocation.request = {"request", "solve", {"test.input", 1, execution_contract::PayloadEncoding::kJson, "{}"}};
    invocation.request.scope = m_scope;
    const auto failure = m_client->AuthorizeExecution(invocation);
    EXPECT_TRUE(failure);
    if (failure) {
        EXPECT_EQ(failure->Code(), execution_contract::ExecutionCode::kUnavailable);
    }
    EXPECT_EQ(m_client->ActiveCalls(), 0U);
    m_client->Close();
    EXPECT_FALSE(m_client->Report(Report()));
    EXPECT_FALSE(m_client->CancelChild(m_scope, "child"));
    EXPECT_EQ(m_state.requests, 2U);
}

TEST_P(TaskInvocationClientTest, WaitsForBlockedReportTailWhileInvocationsAreClosed)
{
    m_state.blocked = ControlState::BlockedMethod::kReport;
    bool accepted = false;
    std::thread reporter([&] { accepted = m_client->Report(Report()); });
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
    std::thread cancellation([&] { accepted = m_client->CancelChild(m_scope, "child"); });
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

INSTANTIATE_TEST_SUITE_P(
    LocalAndControl, TaskInvocationClientTest,
    ::testing::Values(TaskRpcDestination::kLocalNode, TaskRpcDestination::kControl)
);
}  // namespace
}  // namespace dcp
