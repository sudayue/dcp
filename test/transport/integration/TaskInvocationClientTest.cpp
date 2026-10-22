#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>

#include <brpc/closure_guard.h>
#include <brpc/controller.h>
#include <brpc/server.h>
#include <gtest/gtest.h>

#include "infra/identity/Uuid.h"
#include "task_execution.pb.h"
#include "task_lifecycle.pb.h"
#include "transport/ExecutionCodec.h"
#include "transport/TaskInvocationClient.h"
#include "workflow.pb.h"

namespace dcp {
namespace {
using execution_contract::ExecutionActivityError;
using execution_contract::ExecutionActivityPhase;
using execution_contract::ExecutionActivityRequest;
using execution_contract::ExecutionActivityState;
using execution_contract::ExecutionCode;
using execution_contract::ExecutionFact;
using execution_contract::ExecutionFailure;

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
        acquisitionSequence = request->sequence();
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
        querySequence = request->sequence();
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
        releaseSequence = request->sequence();
        phase = task::v13::ExecutionActivityState::RELEASED;
        Reply(*request, *response);
        if (loseRelease) {
            controller->SetFailed("模拟活动许可释放响应丢失");
        }
    }

    std::atomic<int> acquisitions{0};
    std::atomic<int> queries{0};
    std::atomic<int> releases{0};
    std::atomic<std::uint64_t> acquisitionSequence{0};
    std::atomic<std::uint64_t> querySequence{0};
    std::atomic<std::uint64_t> releaseSequence{0};
    std::atomic<task::v13::ExecutionActivityState::Phase> phase{task::v13::ExecutionActivityState::ACQUIRED};
    bool loseAcquisition = false;
    bool loseRelease = false;
    bool loseQuery = false;
    bool wrongSequence = false;
    bool emptyResponse = false;
    std::function<void()> queryObserved;
    std::optional<ExecutionActivityError> error;

private:
    void Reply(const task::v13::ExecutionActivityRequest& request, task::v13::ExecutionActivityResponse& response)
    {
        if (error) {
            protocol::v13::WriteExecutionError(error->failure, error->message, response.mutable_error());
            return;
        }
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
    EXPECT_EQ(service.acquisitionSequence, request.sequence);
    EXPECT_EQ(service.querySequence, request.sequence);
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
    ASSERT_TRUE(std::holds_alternative<ExecutionActivityError>(result));
    EXPECT_EQ(std::get<ExecutionActivityError>(result).failure.code, ExecutionCode::kTransportFailure);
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
    EXPECT_EQ(service.releaseSequence, request.sequence);
    EXPECT_EQ(service.querySequence, request.sequence);
    EXPECT_EQ(client->ActiveCalls(), 0U);
    EXPECT_TRUE(client->WaitDrained(std::chrono::milliseconds(0)));
}

TEST_F(TaskInvocationClientTest, ClosingInvocationsKeepsQueryAndReleaseOpenUntilFullClose)
{
    client->CloseInvocations();
    auto acquisition = client->AcquireActivity(request);
    ASSERT_TRUE(std::holds_alternative<ExecutionActivityError>(acquisition));
    EXPECT_EQ(std::get<ExecutionActivityError>(acquisition).failure.code, ExecutionCode::kUnavailable);
    EXPECT_EQ(service.acquisitions, 0);
    EXPECT_TRUE(std::holds_alternative<ExecutionActivityState>(client->QueryActivity(request)));
    EXPECT_TRUE(std::holds_alternative<ExecutionActivityState>(client->ReleaseActivity(request)));
    client->Close();
    auto query = client->QueryActivity(request);
    ASSERT_TRUE(std::holds_alternative<ExecutionActivityError>(query));
    EXPECT_EQ(std::get<ExecutionActivityError>(query).failure.code, ExecutionCode::kUnavailable);
}

TEST_F(TaskInvocationClientTest, RejectsWrongSequenceUnknownPhaseAndMissingResponse)
{
    service.wrongSequence = true;
    auto result = client->QueryActivity(request);
    ASSERT_TRUE(std::holds_alternative<ExecutionActivityError>(result));
    EXPECT_EQ(std::get<ExecutionActivityError>(result).failure.code, ExecutionCode::kInternal);
    service.wrongSequence = false;
    // 刻意发送未知枚举，验证协议适配明确拒绝未知许可阶段。
    // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange)
    const auto unknownPhase = static_cast<task::v13::ExecutionActivityState::Phase>(77);
    service.phase = unknownPhase;
    result = client->QueryActivity(request);
    ASSERT_TRUE(std::holds_alternative<ExecutionActivityError>(result));
    EXPECT_EQ(std::get<ExecutionActivityError>(result).failure.code, ExecutionCode::kInternal);
    service.emptyResponse = true;
    result = client->QueryActivity(request);
    ASSERT_TRUE(std::holds_alternative<ExecutionActivityError>(result));
    EXPECT_EQ(std::get<ExecutionActivityError>(result).failure.code, ExecutionCode::kInternal);
}

TEST_F(TaskInvocationClientTest, InvalidReferenceDoesNotSendAndBindingChecksTheExactMethod)
{
    request.sequence = 0;
    auto result = client->AcquireActivity(request);
    ASSERT_TRUE(std::holds_alternative<ExecutionActivityError>(result));
    EXPECT_EQ(std::get<ExecutionActivityError>(result).failure.code, ExecutionCode::kInvalidArgument);
    EXPECT_EQ(std::get<ExecutionActivityError>(result).failure.fact, ExecutionFact::kNotStarted);
    EXPECT_EQ(service.acquisitions, 0);
    auto binding = PluginBinding();
    binding.acquireActivity = binding.queryActivity;
    EXPECT_THROW(TaskInvocationClient(endpoint, binding, request.execution.pluginInstanceId), std::invalid_argument);
    binding = PluginBinding();
    binding.releaseActivity = nullptr;
    EXPECT_THROW(TaskInvocationClient(endpoint, binding, request.execution.pluginInstanceId), std::invalid_argument);
}

TEST_F(TaskInvocationClientTest, ErrorMetadataSurvivesEveryActivityResponseAndLostReplyRecovery)
{
    for (const auto fact : {ExecutionFact::kUnspecified, ExecutionFact::kNotStarted, ExecutionFact::kMayContinue}) {
        SCOPED_TRACE(static_cast<int>(fact));
        service.error = ExecutionActivityError{
            ExecutionFailure::Create(ExecutionCode::kExecutionFailed, "原始诊断", 37, fact), "活动许可拒绝说明"
        };
        const auto expectError = [&](const auto& result) {
            const auto* error = std::get_if<ExecutionActivityError>(&result);
            ASSERT_NE(error, nullptr);
            EXPECT_EQ(error->failure, service.error->failure);
            EXPECT_EQ(error->message, service.error->message);
        };
        expectError(client->AcquireActivity(request));
        expectError(client->QueryActivity(request));
        expectError(client->ReleaseActivity(request));
        service.loseAcquisition = true;
        expectError(client->AcquireActivity(request));
        service.loseAcquisition = false;
        service.loseRelease = true;
        expectError(client->ReleaseActivity(request));
        service.loseRelease = false;
        EXPECT_EQ(service.acquisitionSequence, request.sequence);
        EXPECT_EQ(service.releaseSequence, request.sequence);
        EXPECT_EQ(service.querySequence, request.sequence);
    }
    EXPECT_EQ(service.acquisitions, 6);
    EXPECT_EQ(service.releases, 6);
    EXPECT_EQ(service.queries, 9);
}
}  // namespace
}  // namespace dcp
