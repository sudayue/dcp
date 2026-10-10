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
#include "transport/ExecutionV7Codec.h"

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
        invocation.request = {
            GenerateUuidV4(), "run", {"test.input", 1, execution_contract::PayloadEncoding::kJson, {}}
        };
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

    task::v7::AuthorizeExecutionRequest AuthorizationRequest() const
    {
        task::v7::AuthorizeExecutionRequest request;
        protocol::v7::WriteAuthorization(test::Authorization(Invocation()), m_instanceId, &request);
        request.set_input_bytes(17);
        request.set_requester_instance_id(GenerateUuidV4());
        return request;
    }

    TaskInvocationRpcSupport::Ports Ports()
    {
        TaskInvocationRpcSupport::Ports ports;
        ports.authorizeExecution =
            [this](execution_contract::ExecutionAuthorization&) -> std::optional<ExecutionOutcome> {
            ++m_authorizations;
            return std::nullopt;
        };
        ports.invokeChild = [this](
                                execution_contract::ChildInvocation, std::chrono::steady_clock::time_point,
                                execution_contract::ExecutionDone done
                            ) {
            ++m_childInvocations;
            done({ExecutionOutcome::Failed(ExecutionCode::kUnavailable, "测试子调用完成")});
        };
        return ports;
    }

    std::string m_instanceId = GenerateUuidV4();
    int m_authorizations = 0;
    int m_childInvocations = 0;
};

TEST_F(TaskInvocationRpcSupportTest, MissingRequiredPortRejectsConstruction)
{
    auto missingAuthorization = Ports();
    missingAuthorization.authorizeExecution = {};
    EXPECT_THROW(TaskInvocationRpcSupport(m_instanceId, 64, std::move(missingAuthorization)), std::invalid_argument);
    auto missingInvocation = Ports();
    missingInvocation.invokeChild = {};
    EXPECT_THROW(TaskInvocationRpcSupport(m_instanceId, 64, std::move(missingInvocation)), std::invalid_argument);
}

TEST_F(TaskInvocationRpcSupportTest, AuthorizationPreservesShortenedDeadlineAndInputByteCount)
{
    auto ports = Ports();
    ports.authorizeExecution = [this](execution_contract::ExecutionAuthorization& metadata
                               ) -> std::optional<ExecutionOutcome> {
        ++m_authorizations;
        EXPECT_EQ(metadata.inputBytes, 17U);
        EXPECT_EQ(metadata.remainingTimeoutMs, 1000U);
        metadata.remainingTimeoutMs = 37;
        return std::nullopt;
    };
    TaskInvocationRpcSupport rpc(m_instanceId, 64, std::move(ports));
    const auto request = AuthorizationRequest();
    task::v7::AuthorizeExecutionResponse response;
    brpc::Controller controller;
    Completion completion;
    rpc.AuthorizeExecution(&controller, &request, &response, &completion);
    EXPECT_TRUE(response.authorized());
    EXPECT_EQ(response.remaining_timeout_ms(), 37U);
    EXPECT_EQ(response.protocol_version(), 7U);
    EXPECT_EQ(m_authorizations, 1);
    EXPECT_EQ(completion.calls, 1);
    EXPECT_FALSE(controller.Failed());
}

TEST_F(TaskInvocationRpcSupportTest, InvalidAuthorizationCannotReachBusinessPort)
{
    TaskInvocationRpcSupport rpc(m_instanceId, 64, Ports());
    const std::vector<std::function<void(task::v7::AuthorizeExecutionRequest&)>> changes{
        [](auto& request) { request.mutable_binding()->clear_task_id(); },
        [](auto& request) { request.mutable_binding()->set_root_task_id("invalid"); },
        [](auto& request) { request.set_input_bytes(65); },
        [](auto& request) { request.set_expected_instance_id(GenerateUuidV4()); },
    };
    for (const auto& change : changes) {
        auto request = AuthorizationRequest();
        change(request);
        task::v7::AuthorizeExecutionResponse response;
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
    auto ports = Ports();
    ports.authorizeExecution = [](execution_contract::ExecutionAuthorization&) -> std::optional<ExecutionOutcome> {
        return ExecutionOutcome::Failed(ExecutionCode::kUnavailable, "执行绑定已失效");
    };
    TaskInvocationRpcSupport rpc(m_instanceId, 64, std::move(ports));
    const auto request = AuthorizationRequest();
    task::v7::AuthorizeExecutionResponse response;
    Completion completion;
    rpc.AuthorizeExecution(nullptr, &request, &response, &completion);
    EXPECT_FALSE(response.authorized());
    EXPECT_EQ(response.error().message(), "执行绑定已失效");
    EXPECT_EQ(response.remaining_timeout_ms(), 0U);
    EXPECT_EQ(completion.calls, 1);
}

TEST_F(TaskInvocationRpcSupportTest, AuthorizationExceptionFailsControllerAndCompletesOnce)
{
    auto ports = Ports();
    ports.authorizeExecution = [](execution_contract::ExecutionAuthorization&) -> std::optional<ExecutionOutcome> {
        throw std::runtime_error("授权端口异常");
    };
    TaskInvocationRpcSupport rpc(m_instanceId, 64, std::move(ports));
    const auto request = AuthorizationRequest();
    task::v7::AuthorizeExecutionResponse response;
    brpc::Controller controller;
    Completion completion;
    rpc.AuthorizeExecution(&controller, &request, &response, &completion);
    EXPECT_TRUE(controller.Failed());
    EXPECT_FALSE(response.authorized());
    EXPECT_EQ(completion.calls, 1);
}

TEST_F(TaskInvocationRpcSupportTest, DelayedChildReplyDoesNotBorrowAdapterOrRequest)
{
    execution_contract::ExecutionDone pending;
    task::v7::InvokeChildResponse response;
    brpc::Controller controller;
    Completion completion;
    std::string requestId;
    {
        auto ports = Ports();
        ports.invokeChild = [&pending](
                                execution_contract::ChildInvocation, std::chrono::steady_clock::time_point,
                                execution_contract::ExecutionDone done
                            ) { pending = std::move(done); };
        TaskInvocationRpcSupport rpc(m_instanceId, 64, std::move(ports));
        auto invocation = test::Child(Invocation());
        requestId = invocation.request.requestId;
        task::v7::InvokeChildRequest request;
        protocol::v7::WriteChildInvocation(std::move(invocation), m_instanceId, &request);
        rpc.InvokeChild(&controller, &request, &response, &completion);
        ASSERT_TRUE(pending);
        EXPECT_EQ(completion.calls, 0);
    }
    pending({ExecutionOutcome::Failed(ExecutionCode::kUnavailable, "异步结果")});
    pending({ExecutionOutcome::Failed(ExecutionCode::kInternal, "重复结果")});
    pending = {};
    EXPECT_EQ(completion.calls, 1);
    EXPECT_EQ(response.execution().request_id(), requestId);
    EXPECT_EQ(response.execution().error().message(), "异步结果");
    EXPECT_FALSE(controller.Failed());
}

TEST_F(TaskInvocationRpcSupportTest, CallerRejectionCannotReachChildPort)
{
    auto ports = Ports();
    ports.validateCaller = [](execution_contract::ChildInvocation&) -> std::optional<ExecutionOutcome> {
        return ExecutionOutcome::Failed(ExecutionCode::kCancelled, "父作用域已关闭");
    };
    TaskInvocationRpcSupport rpc(m_instanceId, 64, std::move(ports));
    auto invocation = test::Child(Invocation());
    task::v7::InvokeChildRequest request;
    protocol::v7::WriteChildInvocation(std::move(invocation), m_instanceId, &request);
    task::v7::InvokeChildResponse response;
    Completion completion;
    rpc.InvokeChild(nullptr, &request, &response, &completion);
    EXPECT_EQ(response.execution().error().message(), "父作用域已关闭");
    EXPECT_EQ(m_childInvocations, 0);
    EXPECT_EQ(completion.calls, 1);
}

}  // namespace
}  // namespace dcp::task_rpc
