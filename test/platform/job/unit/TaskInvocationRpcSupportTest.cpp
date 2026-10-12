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
        invocation.request = {GenerateUuidV4(), "run", {execution_contract::PayloadEncoding::kJson, {}}};
        const auto rootId = GenerateUuidV4();
        invocation.binding.taskId = rootId;
        invocation.binding.rootTaskId = rootId;
        invocation.binding.controlInstanceId = GenerateUuidV4();
        invocation.binding.nodeInstanceId = m_instanceId;
        invocation.binding.pluginInstanceId = GenerateUuidV4();
        invocation.requesterInstanceId = GenerateUuidV4();
        invocation.remainingTimeoutMs = 1000;
        return invocation;
    }

    task::v9::AuthorizeExecutionRequest AuthorizationRequest() const
    {
        task::v9::AuthorizeExecutionRequest request;
        protocol::v9::WriteAuthorization(test::Authorization(Invocation()), m_instanceId, &request);
        request.set_input_bytes(17);
        request.set_requester_instance_id(GenerateUuidV4());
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
        EXPECT_EQ(metadata.inputBytes, 17U);
        EXPECT_EQ(metadata.remainingTimeoutMs, 1000U);
        metadata.remainingTimeoutMs = 37;
        return std::nullopt;
    };
    TaskInvocationRpcSupport rpc(m_instanceId, 64, std::move(authorize));
    const auto request = AuthorizationRequest();
    task::v9::AuthorizeExecutionResponse response;
    brpc::Controller controller;
    Completion completion;
    rpc.AuthorizeExecution(&controller, &request, &response, &completion);
    EXPECT_TRUE(response.authorized());
    EXPECT_EQ(response.remaining_timeout_ms(), 37U);
    EXPECT_EQ(response.protocol_version(), 9U);
    EXPECT_EQ(m_authorizations, 1);
    EXPECT_EQ(completion.calls, 1);
    EXPECT_FALSE(controller.Failed());
}

TEST_F(TaskInvocationRpcSupportTest, InvalidAuthorizationCannotReachBusinessPort)
{
    TaskInvocationRpcSupport rpc(m_instanceId, 64, Authorizer());
    const std::vector<std::function<void(task::v9::AuthorizeExecutionRequest&)>> changes{
        [](auto& request) { request.mutable_binding()->clear_task_id(); },
        [](auto& request) { request.mutable_binding()->set_root_task_id("invalid"); },
        [](auto& request) { request.set_input_bytes(65); },
        [](auto& request) { request.set_expected_instance_id(GenerateUuidV4()); },
    };
    for (const auto& change : changes) {
        auto request = AuthorizationRequest();
        change(request);
        task::v9::AuthorizeExecutionResponse response;
        brpc::Controller controller;
        Completion completion;
        rpc.AuthorizeExecution(&controller, &request, &response, &completion);
        EXPECT_FALSE(response.authorized());
        EXPECT_TRUE(response.has_error());
        EXPECT_EQ(response.remaining_timeout_ms(), 0U);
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
    task::v9::AuthorizeExecutionResponse response;
    Completion completion;
    rpc.AuthorizeExecution(nullptr, &request, &response, &completion);
    EXPECT_FALSE(response.authorized());
    EXPECT_EQ(response.error().message(), "执行绑定已失效");
    EXPECT_EQ(response.remaining_timeout_ms(), 0U);
    EXPECT_EQ(completion.calls, 1);
}

TEST_F(TaskInvocationRpcSupportTest, AuthorizationExceptionFailsControllerAndCompletesOnce)
{
    auto authorize = [](execution_contract::ExecutionAuthorization&) -> std::optional<ExecutionOutcome> {
        throw std::runtime_error("授权端口异常");
    };
    TaskInvocationRpcSupport rpc(m_instanceId, 64, std::move(authorize));
    const auto request = AuthorizationRequest();
    task::v9::AuthorizeExecutionResponse response;
    brpc::Controller controller;
    Completion completion;
    rpc.AuthorizeExecution(&controller, &request, &response, &completion);
    EXPECT_TRUE(controller.Failed());
    EXPECT_FALSE(response.authorized());
    EXPECT_EQ(completion.calls, 1);
}

}  // namespace
}  // namespace dcp::task_rpc
