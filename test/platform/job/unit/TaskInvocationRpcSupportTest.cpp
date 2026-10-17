#include <chrono>
#include <cstddef>
#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <brpc/controller.h>
#include <gtest/gtest.h>

#include "infra/identity/Uuid.h"
#include "platform/job/TaskInvocationRpcSupport.h"
#include "support/InvocationTestSupport.h"
#include "transport/ExecutionCodec.h"
#include "transport/TaskExecution.h"

namespace dcp::task_rpc {
namespace {
using dcp::BoundExecution;
using execution_contract::ExecutionCode;
using execution_contract::ExecutionOutcome;

struct Completion final : google::protobuf::Closure
{
    int calls = 0;
    void Run() override { ++calls; }
};

class TaskInvocationRpcSupportTest : public ::testing::Test
{
protected:
    task::v12::TaskAssignment AuthorizationRequest() const
    {
        execution_contract::ExecutionAssignment assignment;
        assignment.selection = {{"test.workflow", "1.0.0", std::string(64, 'a')}, "run"};
        const auto rootId = GenerateUuidV4();
        assignment.binding = {rootId, rootId, m_instanceId, GenerateUuidV4(), GenerateUuidV4()};
        assignment.requestId = GenerateUuidV4();
        assignment.inputSize = 17;
        assignment.maxResultSize = 64;
        task::v12::TaskAssignment request;
        protocol::v12::WriteAssignment(
            assignment, std::chrono::steady_clock::now() + std::chrono::seconds(1), &request
        );
        return request;
    }

    TaskInvocationRpcSupport::ExecutionAuthorizer Authorizer()
    {
        return [this](const execution_contract::ExecutionAssignment&, auto&) -> std::optional<ExecutionOutcome> {
            ++m_authorizations;
            return std::nullopt;
        };
    }

    std::string m_instanceId = GenerateUuidV4();
    int m_authorizations = 0;
};

TEST_F(TaskInvocationRpcSupportTest, MissingRequiredPortRejectsConstruction)
{
    EXPECT_THROW(TaskInvocationRpcSupport(m_instanceId, 64, {}), std::invalid_argument);
    EXPECT_THROW(TaskInvocationRpcSupport("invalid", 64, Authorizer()), std::invalid_argument);
    EXPECT_THROW(TaskInvocationRpcSupport(m_instanceId, 0, Authorizer()), std::invalid_argument);
}

TEST_F(TaskInvocationRpcSupportTest, AuthorizationPreservesShortenedDeadlineAndInputByteCount)
{
    auto authorize = [this](
                         const execution_contract::ExecutionAssignment& metadata, auto& deadline
                     ) -> std::optional<ExecutionOutcome> {
        ++m_authorizations;
        EXPECT_EQ(metadata.inputSize, 17U);
        deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(37);
        return std::nullopt;
    };
    TaskInvocationRpcSupport rpc(m_instanceId, 64, std::move(authorize));
    const auto request = AuthorizationRequest();
    task::v12::BoundTaskResponse response;
    brpc::Controller controller;
    Completion completion;
    rpc.ConfirmTaskBinding(&controller, &request, &response, &completion);
    EXPECT_EQ(response.result_case(), task::v12::BoundTaskResponse::kRemainingTimeout);
    EXPECT_GT(response.remaining_timeout(), 0U);
    EXPECT_LE(response.remaining_timeout(), 37U);
    EXPECT_EQ(m_authorizations, 1);
    EXPECT_EQ(completion.calls, 1);
    EXPECT_FALSE(controller.Failed());
}

TEST_F(TaskInvocationRpcSupportTest, InvalidAuthorizationCannotReachBusinessPort)
{
    TaskInvocationRpcSupport rpc(m_instanceId, 64, Authorizer());
    const std::vector<std::function<void(task::v12::TaskAssignment&)>> changes{
        [](auto& request) { request.mutable_binding()->clear_task_id(); },
        [](auto& request) { request.mutable_binding()->set_root_task_id("invalid"); },
        [](auto& request) { request.set_input_size(65); },
        [](auto& request) { request.mutable_binding()->set_control_instance_id(GenerateUuidV4()); },
    };
    for (const auto& change : changes) {
        auto request = AuthorizationRequest();
        change(request);
        task::v12::BoundTaskResponse response;
        brpc::Controller controller;
        Completion completion;
        rpc.ConfirmTaskBinding(&controller, &request, &response, &completion);
        EXPECT_NE(response.result_case(), task::v12::BoundTaskResponse::kRemainingTimeout);
        EXPECT_TRUE(response.has_error());
        EXPECT_EQ(response.remaining_timeout(), 0U);
        EXPECT_EQ(completion.calls, 1);
        EXPECT_FALSE(controller.Failed());
    }
    EXPECT_EQ(m_authorizations, 0);
}

TEST_F(TaskInvocationRpcSupportTest, AuthorizationFailurePreservesBusinessReason)
{
    auto authorize = [](const execution_contract::ExecutionAssignment&, auto&) -> std::optional<ExecutionOutcome> {
        return ExecutionOutcome::Failed(ExecutionCode::kUnavailable, "执行绑定已失效");
    };
    TaskInvocationRpcSupport rpc(m_instanceId, 64, std::move(authorize));
    const auto request = AuthorizationRequest();
    task::v12::BoundTaskResponse response;
    Completion completion;
    rpc.ConfirmTaskBinding(nullptr, &request, &response, &completion);
    EXPECT_NE(response.result_case(), task::v12::BoundTaskResponse::kRemainingTimeout);
    EXPECT_EQ(response.error().message(), "执行绑定已失效");
    EXPECT_EQ(response.remaining_timeout(), 0U);
    EXPECT_EQ(completion.calls, 1);
}

TEST_F(TaskInvocationRpcSupportTest, AuthorizationExceptionFailsControllerAndCompletesOnce)
{
    auto authorize = [](const execution_contract::ExecutionAssignment&, auto&) -> std::optional<ExecutionOutcome> {
        throw std::runtime_error("授权端口异常");
    };
    TaskInvocationRpcSupport rpc(m_instanceId, 64, std::move(authorize));
    const auto request = AuthorizationRequest();
    task::v12::BoundTaskResponse response;
    brpc::Controller controller;
    Completion completion;
    rpc.ConfirmTaskBinding(&controller, &request, &response, &completion);
    EXPECT_TRUE(controller.Failed());
    EXPECT_NE(response.result_case(), task::v12::BoundTaskResponse::kRemainingTimeout);
    EXPECT_EQ(completion.calls, 1);
}

}  // namespace
}  // namespace dcp::task_rpc
