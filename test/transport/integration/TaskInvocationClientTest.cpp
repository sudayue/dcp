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
using execution_contract::ExecutionCode;

class ClaimService final : public dcp::task::PluginTaskService
{
public:
    void ClaimExecution(
        google::protobuf::RpcController* controller, const dcp::task::TaskReference* request,
        dcp::task::BoundTaskResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard completion(done);
        ++claims;
        claimedTask = request->task_id();
        response->set_remaining_timeout(2000);
        if (loseClaim) {
            controller->SetFailed("模拟执行权领取响应丢失");
        }
    }
    void QueryTaskDelivery(
        google::protobuf::RpcController* controller, const dcp::task::QueryTaskDeliveryRequest* request,
        dcp::task::QueryTaskDeliveryResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard completion(done);
        ++queries;
        queriedTask = request->task_id();
        response->set_state(phase);
        if (loseQuery) {
            controller->SetFailed("模拟原任务查询响应丢失");
        }
    }
    std::atomic<int> claims{0};
    std::atomic<int> queries{0};
    std::string claimedTask;
    std::string queriedTask;
    bool loseClaim = false;
    bool loseQuery = false;
    dcp::task::TaskDeliveryState phase = dcp::task::AUTHORIZED;
};

TaskRpcBinding PluginBinding()
{
    TaskRpcBinding binding;
    const auto* tasks = dcp::task::PluginTaskService::descriptor();
    binding.claimExecution = tasks->FindMethodByName("ClaimExecution");
    binding.queryTaskDelivery = tasks->FindMethodByName("QueryTaskDelivery");
    binding.reportExecutionState =
        dcp::execution::ExecutionReportService::descriptor()->FindMethodByName("ReportExecutionState");
    binding.cancelChild = dcp::workflow::WorkflowService::descriptor()->FindMethodByName("CancelChild");
    binding.invokeChildStream = dcp::workflow::WorkflowService::descriptor()->FindMethodByName("InvokeChildStream");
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
        reference = {"不透明任务标识", GenerateUuidV4(), GenerateUuidV4()};
        client = std::make_unique<TaskInvocationClient>(endpoint, PluginBinding(), reference.pluginInstanceId);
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
    ClaimService service;
    brpc::Server server;
    execution_contract::ExecutionReference reference;
    std::string endpoint;
    std::unique_ptr<TaskInvocationClient> client;
};

TEST_F(TaskInvocationClientTest, LostClaimResponseOnlyQueriesTheOriginalTask)
{
    service.loseClaim = true;
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    const auto originalDeadline = deadline;
    EXPECT_FALSE(client->ClaimExecution(reference, deadline));
    EXPECT_EQ(service.claims, 1);
    EXPECT_EQ(service.queries, 1);
    EXPECT_EQ(service.claimedTask, reference.taskId);
    EXPECT_EQ(service.queriedTask, reference.taskId);
    EXPECT_LE(deadline, originalDeadline);
    EXPECT_EQ(client->ActiveCalls(), 0U);
}

TEST_F(TaskInvocationClientTest, LostClaimAndQueryCannotAuthorizeOrRepeatExecution)
{
    service.loseClaim = true;
    service.loseQuery = true;
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    EXPECT_TRUE(client->ClaimExecution(reference, deadline));
    EXPECT_EQ(service.claims, 1);
    EXPECT_EQ(service.queries, 1);
}

TEST_F(TaskInvocationClientTest, CancelledOriginalTaskCannotRecoverLostClaim)
{
    service.loseClaim = true;
    service.phase = dcp::task::DELIVERY_CANCELLED;
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    EXPECT_TRUE(client->ClaimExecution(reference, deadline));
    EXPECT_EQ(service.claims, 1);
    EXPECT_EQ(service.queries, 1);
}

TEST_F(TaskInvocationClientTest, ClosingInvocationsRejectsNewClaims)
{
    client->CloseInvocations();
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    const auto failure = client->ClaimExecution(reference, deadline);
    if (!failure) {
        FAIL() << "关闭调用入口后应返回不可用错误";
    }
    EXPECT_EQ(failure->Code(), ExecutionCode::kUnavailable);
    EXPECT_EQ(service.claims, 0);
    EXPECT_EQ(service.queries, 0);
}
}  // namespace
}  // namespace dcp
