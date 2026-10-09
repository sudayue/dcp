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
#include "infra/protocol/ExecutionV4Codec.h"
#include "infra/protocol/TaskInvocationRpcSupport.h"

namespace dcp::task_rpc {
namespace {
using execution_contract::ExecutionCode;
using execution_contract::ExecutionInvocation;
using execution_contract::ExecutionOutcome;

struct Completion final : google::protobuf::Closure
{
    int calls = 0;
    void Run() override { ++calls; }
};

class TaskInvocationRpcSupportTest : public ::testing::Test
{
protected:
    ExecutionInvocation Invocation() const
    {
        ExecutionInvocation invocation;
        invocation.target = {"test.workflow", "1.0.0", std::string(64, 'a')};
        invocation.request = {
            GenerateUuidV4(), "run", {"test.input", 1, execution_contract::PayloadEncoding::kJson, {}}
        };
        const auto rootId = GenerateUuidV4();
        invocation.request.scope = execution_contract::TaskScope{rootId,
                                                                 rootId,
                                                                 {},
                                                                 GenerateUuidV4(),
                                                                 GenerateUuidV4(),
                                                                 m_instanceId,
                                                                 GenerateUuidV4(),
                                                                 PluginOperationKind::kWorkflow,
                                                                 0};
        invocation.remainingTimeoutMs = 1000;
        return invocation;
    }

    task::v4::AuthorizeExecutionRequest AuthorizationRequest() const
    {
        task::v4::AuthorizeExecutionRequest request;
        protocol::v4::WriteInvocation(Invocation(), m_instanceId, request.mutable_metadata());
        request.set_input_bytes(17);
        return request;
    }

    TaskInvocationRpcSupport::Ports Ports()
    {
        TaskInvocationRpcSupport::Ports ports;
        ports.authorizeExecution = [this](ExecutionInvocation&, std::size_t) -> std::optional<ExecutionOutcome> {
            ++m_authorizations;
            return std::nullopt;
        };
        ports.invokeChild =
            [this](ExecutionInvocation, std::chrono::steady_clock::time_point, execution_contract::ChildDone done) {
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
    ports.authorizeExecution =
        [this](ExecutionInvocation& metadata, std::size_t inputBytes) -> std::optional<ExecutionOutcome> {
        ++m_authorizations;
        EXPECT_EQ(inputBytes, 17U);
        EXPECT_EQ(metadata.request.input.ByteSize(), 0U);
        EXPECT_EQ(metadata.remainingTimeoutMs, 1000U);
        metadata.remainingTimeoutMs = 37;
        return std::nullopt;
    };
    TaskInvocationRpcSupport rpc(m_instanceId, 64, std::move(ports));
    const auto request = AuthorizationRequest();
    task::v4::AuthorizeExecutionResponse response;
    brpc::Controller controller;
    Completion completion;
    rpc.AuthorizeExecution(&controller, &request, &response, &completion);
    EXPECT_TRUE(response.authorized());
    EXPECT_EQ(response.remaining_timeout_ms(), 37U);
    EXPECT_EQ(response.protocol_version(), 4U);
    EXPECT_EQ(m_authorizations, 1);
    EXPECT_EQ(completion.calls, 1);
    EXPECT_FALSE(controller.Failed());
}

TEST_F(TaskInvocationRpcSupportTest, InvalidAuthorizationCannotReachBusinessPort)
{
    TaskInvocationRpcSupport rpc(m_instanceId, 64, Ports());
    const std::vector<std::function<void(task::v4::AuthorizeExecutionRequest&)>> changes{
        [](auto& request) { request.mutable_metadata()->clear_scope(); },
        [](auto& request) { *request.mutable_metadata()->mutable_caller_scope() = request.metadata().scope(); },
        [](auto& request) { request.set_input_bytes(65); },
        [](auto& request) { request.mutable_metadata()->set_expected_instance_id(GenerateUuidV4()); },
    };
    for (const auto& change : changes) {
        auto request = AuthorizationRequest();
        change(request);
        task::v4::AuthorizeExecutionResponse response;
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
    ports.authorizeExecution = [](ExecutionInvocation&, std::size_t) -> std::optional<ExecutionOutcome> {
        return ExecutionOutcome::Failed(ExecutionCode::kUnavailable, "执行绑定已失效");
    };
    TaskInvocationRpcSupport rpc(m_instanceId, 64, std::move(ports));
    const auto request = AuthorizationRequest();
    task::v4::AuthorizeExecutionResponse response;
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
    ports.authorizeExecution = [](ExecutionInvocation&, std::size_t) -> std::optional<ExecutionOutcome> {
        throw std::runtime_error("授权端口异常");
    };
    TaskInvocationRpcSupport rpc(m_instanceId, 64, std::move(ports));
    const auto request = AuthorizationRequest();
    task::v4::AuthorizeExecutionResponse response;
    brpc::Controller controller;
    Completion completion;
    rpc.AuthorizeExecution(&controller, &request, &response, &completion);
    EXPECT_TRUE(controller.Failed());
    EXPECT_FALSE(response.authorized());
    EXPECT_EQ(completion.calls, 1);
}

TEST_F(TaskInvocationRpcSupportTest, DelayedChildReplyDoesNotBorrowAdapterOrRequest)
{
    execution_contract::ChildDone pending;
    task::v4::InvokeChildResponse response;
    brpc::Controller controller;
    Completion completion;
    std::string requestId;
    {
        auto ports = Ports();
        ports.invokeChild =
            [&pending](ExecutionInvocation, std::chrono::steady_clock::time_point, execution_contract::ChildDone done) {
                pending = std::move(done);
            };
        TaskInvocationRpcSupport rpc(m_instanceId, 64, std::move(ports));
        auto invocation = Invocation();
        invocation.callerScope = invocation.request.scope;
        invocation.request.scope.reset();
        requestId = invocation.request.requestId;
        execution::v4::ExecuteRequest request;
        protocol::v4::WriteInvocation(std::move(invocation), m_instanceId, &request);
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
    ports.validateCaller = [](const execution_contract::TaskScope&) -> std::optional<ExecutionOutcome> {
        return ExecutionOutcome::Failed(ExecutionCode::kCancelled, "父作用域已关闭");
    };
    TaskInvocationRpcSupport rpc(m_instanceId, 64, std::move(ports));
    auto invocation = Invocation();
    invocation.callerScope = invocation.request.scope;
    invocation.request.scope.reset();
    execution::v4::ExecuteRequest request;
    protocol::v4::WriteInvocation(std::move(invocation), m_instanceId, &request);
    task::v4::InvokeChildResponse response;
    Completion completion;
    rpc.InvokeChild(nullptr, &request, &response, &completion);
    EXPECT_EQ(response.execution().error().message(), "父作用域已关闭");
    EXPECT_EQ(m_childInvocations, 0);
    EXPECT_EQ(completion.calls, 1);
}

}  // namespace
}  // namespace dcp::task_rpc
