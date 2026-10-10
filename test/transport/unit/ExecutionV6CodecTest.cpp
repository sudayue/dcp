#include <string>
#include <type_traits>

#include <gtest/gtest.h>

#include "contracts/ValueFormat.h"
#include "infra/identity/Uuid.h"
#include "transport/ExecutionV6Codec.h"

namespace dcp {
namespace {
execution_contract::BoundExecution Bound()
{
    execution_contract::BoundExecution value;
    value.target = {"test.plugin", "1.0", std::string(64, 'a')};
    value.request = {"request-1", "solve", {"test.input", 1, execution_contract::PayloadEncoding::kJson, "{}"}};
    value.binding = {GenerateUuidV4(), GenerateUuidV4(), GenerateUuidV4(), GenerateUuidV4(), GenerateUuidV4()};
    return value;
}
TEST(ExecutionV6CodecTest, BoundExecutionRequiresCompleteBindingAndRejectsV5)
{
    auto bound = Bound();
    const auto binding = bound.binding;
    execution::v6::ExecuteRequest wire;
    const auto receiver = GenerateUuidV4();
    protocol::v6::WriteInvocation(std::move(bound), receiver, &wire);
    std::string error;
    auto decoded = protocol::v6::ReadInvocation(wire, 1024, error);
    ASSERT_TRUE(decoded) << error;
    EXPECT_EQ(decoded->binding.taskId, binding.taskId);
    EXPECT_EQ(decoded->binding.pluginInstanceId, binding.pluginInstanceId);
    wire.mutable_binding()->clear_node_instance_id();
    EXPECT_FALSE(protocol::v6::ReadInvocation(wire, 1024, error));
    wire.mutable_binding()->set_node_instance_id(binding.nodeInstanceId);
    wire.set_protocol_version(5);
    EXPECT_FALSE(protocol::v6::ReadInvocation(wire, 1024, error));
}
TEST(ExecutionV6CodecTest, ChildRequestDoesNotCarryAnExecutionBinding)
{
    execution_contract::ChildInvocation child;
    child.target = {"test.plugin", "1.0", std::string(64, 'a')};
    child.request = {"child-1", "solve", {"test.input", 1, execution_contract::PayloadEncoding::kJson, "{}"}};
    child.callerTaskId = GenerateUuidV4();
    child.requesterInstanceId = GenerateUuidV4();
    const auto parent = child.callerTaskId;
    task::v6::InvokeChildRequest wire;
    protocol::v6::WriteChildInvocation(std::move(child), GenerateUuidV4(), &wire);
    std::string error;
    auto decoded = protocol::v6::ReadChildInvocation(wire, 1024, error);
    ASSERT_TRUE(decoded) << error;
    EXPECT_EQ(decoded->callerTaskId, parent);
    EXPECT_EQ(decoded->request.input.InlineData(), "{}");
    wire.clear_caller_task_id();
    EXPECT_FALSE(protocol::v6::ReadChildInvocation(wire, 1024, error));
}
TEST(ExecutionV6CodecTest, AuthorizationContainsLengthAndSchemaWithoutPayload)
{
    auto bound = Bound();
    execution_contract::ExecutionAuthorization authorization{
        execution_contract::MakePluginSelection(bound),
        bound.binding,
        bound.request.requestId,
        bound.remainingTimeoutMs,
        bound.maxResultBytes,
        123,
        GenerateUuidV4()
    };
    task::v6::AuthorizeExecutionRequest wire;
    protocol::v6::WriteAuthorization(authorization, GenerateUuidV4(), &wire);
    std::string error;
    const auto decoded = protocol::v6::ReadAuthorization(wire, 123, error);
    ASSERT_TRUE(decoded) << error;
    EXPECT_EQ(decoded->selection, authorization.selection);
    EXPECT_EQ(decoded->inputBytes, 123U);
    EXPECT_FALSE(protocol::v6::ReadAuthorization(wire, 122, error));
}
TEST(ExecutionV6CodecTest, ReferenceOwnsOneSchemaAndConsumptionIsExplicitlyTransferred)
{
    data::DataReference reference{
        GenerateUuidV4(),
        GenerateUuidV4(),
        GenerateUuidV4(),
        {"test.input", 2, execution_contract::PayloadEncoding::kProtobuf},
        65537,
        std::string(64, 'a')
    };
    execution_contract::ExecutionPayload payload(data::DataConsumption{reference, std::string(64, 'b')});
    static_assert(!std::is_copy_constructible_v<execution_contract::ExecutionPayload>);
    auto readonly = payload.MakeReadOnlyReference();
    EXPECT_EQ(*readonly.Reference(), reference);
    EXPECT_FALSE(readonly.ConsumptionToken());
    execution::v6::ExecutionPayload wire;
    protocol::v6::WritePayload(std::move(payload), &wire);
    EXPECT_TRUE(wire.has_referenced_payload());
    EXPECT_FALSE(wire.has_inline_payload());
    std::string error;
    EXPECT_FALSE(protocol::v6::ReadPayload(wire, 65536, error));
    auto decoded = protocol::v6::ReadPayload(wire, 65537, error);
    ASSERT_TRUE(decoded) << error;
    ASSERT_TRUE(decoded->ConsumptionToken());
    EXPECT_EQ(*decoded->ConsumptionToken(), std::string(64, 'b'));
    EXPECT_EQ(decoded->Schema().version, 2U);
    wire.mutable_referenced_payload()->set_consumption_token("非法凭证");
    EXPECT_FALSE(protocol::v6::ReadPayload(wire, 65537, error));
}
TEST(ExecutionV6CodecTest, ProgressPreservesRevisionAndRejectsInvalidStage)
{
    execution_contract::ExecutionState state{
        GenerateUuidV4(),
        execution_contract::ExecutionPhase::kAccepted,
        {},
        {},
        execution_contract::ExecutionProgress{"Calculating", 2, 3, 17}
    };
    execution::v6::ExecutionState wire;
    protocol::v6::WriteExecutionState(state, &wire);
    auto decoded = protocol::v6::ReadExecutionState(wire);
    ASSERT_TRUE(decoded && decoded->progress);
    EXPECT_EQ(decoded->progress->revision, 17U);
    wire.set_progress_stage("");
    EXPECT_FALSE(protocol::v6::ReadExecutionState(wire));
    wire.set_progress_stage(std::string(129, 'x'));
    EXPECT_FALSE(protocol::v6::ReadExecutionState(wire));
}
}  // namespace
}  // namespace dcp
