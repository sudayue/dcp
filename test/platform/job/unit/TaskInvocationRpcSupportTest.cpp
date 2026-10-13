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

namespace dcp::task_rpc {
namespace {
using execution_contract::BoundExecution;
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
    BoundExecution Invocation() const
    {
        BoundExecution invocation;
        invocation.target = {"test.workflow", "1.0.0", std::string(64, 'a')};
        invocation.request = {GenerateUuidV4(), "run", execution_contract::PayloadEncoding::kJson, {}};
        const auto rootId = GenerateUuidV4();
        invocation.binding.taskId = rootId;
        invocation.binding.rootTaskId = rootId;
        invocation.binding.controlInstanceId = GenerateUuidV4();
        invocation.binding.nodeInstanceId = m_instanceId;
        invocation.binding.pluginInstanceId = GenerateUuidV4();
        invocation.requesterInstanceId = GenerateUuidV4();
        invocation.remainingTimeout = 1000;
        return invocation;
    }

    task::v10::BoundTaskHeader AuthorizationRequest() const
    {
        task::v10::BoundTaskHeader request;
        protocol::v10::WriteStreamAuthorization(test::Authorization(Invocation()), m_instanceId, &request);
        request.mutable_call()->set_input_size(17);
        return request;
    }

    TaskInvocationRpcSupport::ExecutionAuthorizer Authorizer()
    {
        return [this](execution_contract::ExecutionAuthorization&) -> std::optional<ExecutionOutcome> {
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
    auto authorize = [this](execution_contract::ExecutionAuthorization& metadata) -> std::optional<ExecutionOutcome> {
        ++m_authorizations;
        EXPECT_EQ(metadata.inputSize, 17U);
        EXPECT_EQ(metadata.remainingTimeout, 1000U);
        metadata.remainingTimeout = 37;
        return std::nullopt;
    };
    TaskInvocationRpcSupport rpc(m_instanceId, 64, std::move(authorize));
    const auto request = AuthorizationRequest();
    task::v10::BoundTaskResponse response;
    brpc::Controller controller;
    Completion completion;
    rpc.ClaimExecution(&controller, &request, &response, &completion);
    EXPECT_EQ(response.result_case(), task::v10::BoundTaskResponse::kRemainingTimeout);
    EXPECT_EQ(response.remaining_timeout(), 37U);
    EXPECT_EQ(m_authorizations, 1);
    EXPECT_EQ(completion.calls, 1);
    EXPECT_FALSE(controller.Failed());
}

TEST_F(TaskInvocationRpcSupportTest, InvalidAuthorizationCannotReachBusinessPort)
{
    TaskInvocationRpcSupport rpc(m_instanceId, 64, Authorizer());
    const std::vector<std::function<void(task::v10::BoundTaskHeader&)>> changes{
        [](auto& request) { request.mutable_binding()->clear_task_id(); },
        [](auto& request) { request.mutable_binding()->set_root_task_id("invalid"); },
        [](auto& request) { request.mutable_call()->set_input_size(65); },
        [](auto& request) { request.mutable_binding()->set_node_instance_id(GenerateUuidV4()); },
    };
    for (const auto& change : changes) {
        auto request = AuthorizationRequest();
        change(request);
        task::v10::BoundTaskResponse response;
        brpc::Controller controller;
        Completion completion;
        rpc.ClaimExecution(&controller, &request, &response, &completion);
        EXPECT_NE(response.result_case(), task::v10::BoundTaskResponse::kRemainingTimeout);
        EXPECT_TRUE(response.has_error());
        EXPECT_EQ(response.remaining_timeout(), 0U);
        EXPECT_EQ(completion.calls, 1);
        EXPECT_FALSE(controller.Failed());
    }
    EXPECT_EQ(m_authorizations, 0);
}

TEST_F(TaskInvocationRpcSupportTest, AuthorizationFailurePreservesBusinessReason)
{
    auto authorize = [](execution_contract::ExecutionAuthorization&) -> std::optional<ExecutionOutcome> {
        return ExecutionOutcome::Failed(ExecutionCode::kUnavailable, "执行绑定已失效");
    };
    TaskInvocationRpcSupport rpc(m_instanceId, 64, std::move(authorize));
    const auto request = AuthorizationRequest();
    task::v10::BoundTaskResponse response;
    Completion completion;
    rpc.ClaimExecution(nullptr, &request, &response, &completion);
    EXPECT_NE(response.result_case(), task::v10::BoundTaskResponse::kRemainingTimeout);
    EXPECT_EQ(response.error().message(), "执行绑定已失效");
    EXPECT_EQ(response.remaining_timeout(), 0U);
    EXPECT_EQ(completion.calls, 1);
}

TEST_F(TaskInvocationRpcSupportTest, ConfirmationAndClaimDeriveTheSenderFromTheirBoundRole)
{
    auto request = AuthorizationRequest();
    request.mutable_binding()->set_control_instance_id(m_instanceId);
    auto authorize = [&](execution_contract::ExecutionAuthorization& metadata) -> std::optional<ExecutionOutcome> {
        ++m_authorizations;
        if (m_authorizations == 1) {
            EXPECT_EQ(metadata.requesterInstanceId, request.binding().node_instance_id());
        } else {
            EXPECT_EQ(metadata.requesterInstanceId, request.binding().plugin_instance_id());
        }
        return std::nullopt;
    };
    TaskInvocationRpcSupport rpc(m_instanceId, 64, std::move(authorize));
    task::v10::BoundTaskResponse response;
    Completion completion;
    rpc.ConfirmTaskBinding(nullptr, &request, &response, &completion);
    EXPECT_EQ(response.result_case(), task::v10::BoundTaskResponse::kRemainingTimeout);
    rpc.ClaimExecution(nullptr, &request, &response, &completion);
    EXPECT_EQ(response.result_case(), task::v10::BoundTaskResponse::kRemainingTimeout);
    EXPECT_EQ(m_authorizations, 2);
    EXPECT_EQ(completion.calls, 2);

    request.mutable_binding()->set_control_instance_id(GenerateUuidV4());
    rpc.ConfirmTaskBinding(nullptr, &request, &response, &completion);
    ASSERT_TRUE(response.has_error());
    EXPECT_EQ(response.error().code(), execution::v10::ExecutionError::INSTANCE_MISMATCH);
    EXPECT_EQ(m_authorizations, 2);
}

TEST_F(TaskInvocationRpcSupportTest, AuthorizationExceptionFailsControllerAndCompletesOnce)
{
    auto authorize = [](execution_contract::ExecutionAuthorization&) -> std::optional<ExecutionOutcome> {
        throw std::runtime_error("授权端口异常");
    };
    TaskInvocationRpcSupport rpc(m_instanceId, 64, std::move(authorize));
    const auto request = AuthorizationRequest();
    task::v10::BoundTaskResponse response;
    brpc::Controller controller;
    Completion completion;
    rpc.ClaimExecution(&controller, &request, &response, &completion);
    EXPECT_TRUE(controller.Failed());
    EXPECT_NE(response.result_case(), task::v10::BoundTaskResponse::kRemainingTimeout);
    EXPECT_EQ(completion.calls, 1);
}

}  // namespace
}  // namespace dcp::task_rpc
