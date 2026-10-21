#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>

#include <brpc/closure_guard.h>
#include <brpc/controller.h>
#include <brpc/server.h>
#include <gtest/gtest.h>

#include "infra/identity/Uuid.h"
#include "task_execution.pb.h"
#include "task_lifecycle.pb.h"
#include "transport/TaskInvocationClient.h"
#include "workflow.pb.h"

namespace dcp {
namespace {
using execution_contract::ExecutionActivityPhase;
using execution_contract::ExecutionActivityRequest;
using execution_contract::ExecutionActivityState;
using execution_contract::ExecutionCode;
using execution_contract::ExecutionOutcome;

class ActivityService final : public task::v13::PluginTaskService
{
public:
    void AcquireExecutionActivity(
        google::protobuf::RpcController* controller, const task::v13::ExecutionActivityRequest* request,
        task::v13::ExecutionActivityResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard completion(done);
        ++acquisitions;
        Reply(*request, *response);
        if (loseAcquisition) {
            controller->SetFailed("模拟活动许可申请响应丢失");
        }
    }
    void QueryExecutionActivity(
        google::protobuf::RpcController* controller, const task::v13::ExecutionActivityRequest* request,
        task::v13::ExecutionActivityResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard completion(done);
        ++queries;
        if (queryObserved) {
            queryObserved();
        }
        Reply(*request, *response);
        if (loseQuery) {
            controller->SetFailed("模拟活动许可查询响应丢失");
        }
    }
    void ReleaseExecutionActivity(
        google::protobuf::RpcController* controller, const task::v13::ExecutionActivityRequest* request,
        task::v13::ExecutionActivityResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard completion(done);
        ++releases;
        phase = task::v13::ExecutionActivityState::RELEASED;
        Reply(*request, *response);
        if (loseRelease) {
            controller->SetFailed("模拟活动许可释放响应丢失");
        }
    }

    std::atomic<int> acquisitions{0};
    std::atomic<int> queries{0};
    std::atomic<int> releases{0};
    std::atomic<task::v13::ExecutionActivityState::Phase> phase{task::v13::ExecutionActivityState::ACQUIRED};
    bool loseAcquisition = false;
    bool loseRelease = false;
    bool loseQuery = false;
    bool wrongSequence = false;
    bool emptyResponse = false;
    std::function<void()> queryObserved;

private:
    void Reply(const task::v13::ExecutionActivityRequest& request, task::v13::ExecutionActivityResponse& response)
    {
        if (emptyResponse) {
            return;
        }
        auto* state = response.mutable_state();
        state->set_sequence(request.sequence() + (wrongSequence ? 1 : 0));
        state->set_phase(phase.load());
    }
};

TaskRpcBinding PluginBinding()
{
    TaskRpcBinding binding;
    const auto* tasks = task::v13::PluginTaskService::descriptor();
    binding.claimExecution = tasks->FindMethodByName("ClaimExecution");
    binding.queryTaskDelivery = tasks->FindMethodByName("QueryTaskDelivery");
    binding.acquireActivity = tasks->FindMethodByName("AcquireExecutionActivity");
    binding.queryActivity = tasks->FindMethodByName("QueryExecutionActivity");
    binding.releaseActivity = tasks->FindMethodByName("ReleaseExecutionActivity");
    binding.reportExecutionState =
        execution::v13::ExecutionReportService::descriptor()->FindMethodByName("ReportExecutionState");
    binding.cancelChild = workflow::v13::WorkflowService::descriptor()->FindMethodByName("CancelChild");
    binding.invokeChildStream = workflow::v13::WorkflowService::descriptor()->FindMethodByName("InvokeChildStream");
    return binding;
}

class TaskInvocationClientTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        ASSERT_EQ(server.AddService(&service, brpc::SERVER_DOESNT_OWN_SERVICE), 0);
        ASSERT_EQ(server.Start("127.0.0.1:0", nullptr), 0);
        endpoint = "127.0.0.1:" + std::to_string(server.listen_address().port);
        request = {{"不透明任务标识", GenerateUuidV4(), GenerateUuidV4()}, 7};
        client = std::make_unique<TaskInvocationClient>(endpoint, PluginBinding(), request.execution.pluginInstanceId);
    }
    void TearDown() override
    {
        if (client) {
            client->Close();
            EXPECT_TRUE(client->WaitDrained(std::chrono::seconds(2)));
            client.reset();
        }
        server.Stop(0);
        server.Join();
    }
    ActivityService service;
    brpc::Server server;
    ExecutionActivityRequest request;
    std::string endpoint;
    std::unique_ptr<TaskInvocationClient> client;
};

TEST_F(TaskInvocationClientTest, LostAcquisitionResponseQueriesTheSamePermitWithoutAnotherAcquisition)
{
    service.loseAcquisition = true;
    service.queryObserved = [this] {
        EXPECT_EQ(client->ActiveCalls(), 2U);
        EXPECT_FALSE(client->WaitDrained(std::chrono::milliseconds(0)));
    };
    auto result = client->AcquireActivity(request);
    ASSERT_TRUE(std::holds_alternative<ExecutionActivityState>(result));
    const auto state = std::get<ExecutionActivityState>(result);
    EXPECT_EQ(state.sequence, request.sequence);
    EXPECT_EQ(state.phase, ExecutionActivityPhase::kAcquired);
    EXPECT_EQ(service.acquisitions, 1);
    EXPECT_EQ(service.queries, 1);
    EXPECT_EQ(client->ActiveCalls(), 0U);
    EXPECT_TRUE(client->WaitDrained(std::chrono::milliseconds(0)));
}

TEST_F(TaskInvocationClientTest, WaitingIsReturnedWithoutAutomaticallyAcquiringAgain)
{
    service.phase = task::v13::ExecutionActivityState::WAITING;
    const auto result = client->AcquireActivity(request);
    ASSERT_TRUE(std::holds_alternative<ExecutionActivityState>(result));
    EXPECT_EQ(std::get<ExecutionActivityState>(result).phase, ExecutionActivityPhase::kWaiting);
    EXPECT_EQ(service.acquisitions, 1);
    EXPECT_EQ(service.queries, 0);
}

TEST_F(TaskInvocationClientTest, LostRecoveryQueryDoesNotRepeatEitherRequest)
{
    service.loseAcquisition = true;
    service.loseQuery = true;
    const auto result = client->AcquireActivity(request);
    ASSERT_TRUE(std::holds_alternative<ExecutionOutcome>(result));
    EXPECT_EQ(std::get<ExecutionOutcome>(result).Code(), ExecutionCode::kTransportFailure);
    EXPECT_EQ(service.acquisitions, 1);
    EXPECT_EQ(service.queries, 1);
    EXPECT_EQ(client->ActiveCalls(), 0U);
    EXPECT_TRUE(client->WaitDrained(std::chrono::milliseconds(0)));
}

TEST_F(TaskInvocationClientTest, LostReleaseResponseQueriesTheOriginalReleasedPermit)
{
    service.loseRelease = true;
    service.queryObserved = [this] {
        EXPECT_EQ(client->ActiveCalls(), 2U);
        EXPECT_FALSE(client->WaitDrained(std::chrono::milliseconds(0)));
    };
    auto result = client->ReleaseActivity(request);
    ASSERT_TRUE(std::holds_alternative<ExecutionActivityState>(result));
    EXPECT_EQ(std::get<ExecutionActivityState>(result).phase, ExecutionActivityPhase::kReleased);
    EXPECT_EQ(service.releases, 1);
    EXPECT_EQ(service.queries, 1);
    EXPECT_EQ(client->ActiveCalls(), 0U);
    EXPECT_TRUE(client->WaitDrained(std::chrono::milliseconds(0)));
}

TEST_F(TaskInvocationClientTest, ClosingInvocationsKeepsQueryAndReleaseOpenUntilFullClose)
{
    client->CloseInvocations();
    auto acquisition = client->AcquireActivity(request);
    ASSERT_TRUE(std::holds_alternative<ExecutionOutcome>(acquisition));
    EXPECT_EQ(std::get<ExecutionOutcome>(acquisition).Code(), ExecutionCode::kUnavailable);
    EXPECT_EQ(service.acquisitions, 0);
    EXPECT_TRUE(std::holds_alternative<ExecutionActivityState>(client->QueryActivity(request)));
    EXPECT_TRUE(std::holds_alternative<ExecutionActivityState>(client->ReleaseActivity(request)));
    client->Close();
    auto query = client->QueryActivity(request);
    ASSERT_TRUE(std::holds_alternative<ExecutionOutcome>(query));
    EXPECT_EQ(std::get<ExecutionOutcome>(query).Code(), ExecutionCode::kUnavailable);
}

TEST_F(TaskInvocationClientTest, RejectsWrongSequenceUnknownPhaseAndMissingResponse)
{
    service.wrongSequence = true;
    auto result = client->QueryActivity(request);
    ASSERT_TRUE(std::holds_alternative<ExecutionOutcome>(result));
    EXPECT_EQ(std::get<ExecutionOutcome>(result).Code(), ExecutionCode::kInternal);
    service.wrongSequence = false;
    service.phase = static_cast<task::v13::ExecutionActivityState::Phase>(77);
    result = client->QueryActivity(request);
    ASSERT_TRUE(std::holds_alternative<ExecutionOutcome>(result));
    EXPECT_EQ(std::get<ExecutionOutcome>(result).Code(), ExecutionCode::kInternal);
    service.emptyResponse = true;
    result = client->QueryActivity(request);
    ASSERT_TRUE(std::holds_alternative<ExecutionOutcome>(result));
    EXPECT_EQ(std::get<ExecutionOutcome>(result).Code(), ExecutionCode::kInternal);
}

TEST_F(TaskInvocationClientTest, InvalidReferenceDoesNotSendAndBindingChecksTheExactMethod)
{
    request.sequence = 0;
    auto result = client->AcquireActivity(request);
    ASSERT_TRUE(std::holds_alternative<ExecutionOutcome>(result));
    EXPECT_EQ(std::get<ExecutionOutcome>(result).Code(), ExecutionCode::kInvalidArgument);
    EXPECT_EQ(service.acquisitions, 0);
    auto binding = PluginBinding();
    binding.acquireActivity = binding.queryActivity;
    EXPECT_THROW(TaskInvocationClient(endpoint, binding, request.execution.pluginInstanceId), std::invalid_argument);
    binding = PluginBinding();
    binding.releaseActivity = nullptr;
    EXPECT_THROW(TaskInvocationClient(endpoint, binding, request.execution.pluginInstanceId), std::invalid_argument);
}
}  // namespace
}  // namespace dcp
