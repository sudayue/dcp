#include <stdexcept>
#include <string>
#include <type_traits>

#include <gtest/gtest.h>

#include "contracts/ValueFormat.h"
#include "infra/identity/Uuid.h"
#include "transport/ExecutionCodec.h"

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
TEST(ExecutionCodecTest, DeliveryReportHasOnlyMetadataAndRejectsLengthOrTargetMismatch)
{
    const auto bound = Bound();
    const auto selection = execution_contract::MakePluginSelection(bound);
    const PayloadSchema schema{"test.output", 1, execution_contract::PayloadEncoding::kJson};
    const auto instance = GenerateUuidV4();
    const TaskReport report{
        TaskDelivered{schema, 1024 * 1024 + 3, {selection.release, selection.operation, instance}}, "已交付"
    };
    task_stream::v8::DeliveryOutcome wire;
    protocol::v8::WriteTaskReport(bound.request.requestId, selection, schema, instance, report, &wire);
    const auto* fields = wire.delivered().GetDescriptor();
    EXPECT_EQ(fields->FindFieldByName("data"), nullptr);
    EXPECT_EQ(fields->FindFieldByName("output"), nullptr);
    EXPECT_EQ(fields->FindFieldByName("reference"), nullptr);
    auto decoded = protocol::v8::ReadTaskReport(wire, bound.request.requestId, selection, schema, 2 * 1024 * 1024);
    ASSERT_TRUE(decoded.IsSucceeded());
    EXPECT_EQ(std::get<TaskDelivered>(decoded.value).bytes, 1024 * 1024 + 3U);
    EXPECT_EQ(std::get<TaskDelivered>(decoded.value).receipt.pluginInstanceId, instance);
    EXPECT_FALSE(protocol::v8::ReadTaskReport(wire, bound.request.requestId, selection, schema, 1024).IsSucceeded());
    wire.mutable_delivered()->mutable_target()->set_operation("different");
    EXPECT_FALSE(
        protocol::v8::ReadTaskReport(wire, bound.request.requestId, selection, schema, 2 * 1024 * 1024).IsSucceeded()
    );
}

TEST(ExecutionCodecTest, InlinePayloadHonorsRpcAndCallerByteLimits)
{
    const PayloadSchema schema{"test.input", 1, execution_contract::PayloadEncoding::kJson};
    const auto limit = protocol::v8::kMaxInlineRpcBytes;
    execution::v8::ExecutionPayload wire;
    protocol::v8::WritePayload(execution_contract::ExecutionPayload{schema, std::string(limit, 'x')}, &wire);
    std::string error;
    auto decoded = protocol::v8::ReadPayload(wire, limit, error);
    ASSERT_TRUE(decoded) << error;
    EXPECT_EQ(decoded->ByteSize(), limit);
    EXPECT_FALSE(protocol::v8::ReadPayload(wire, limit - 1, error));
    wire.mutable_inline_payload()->mutable_data()->push_back('x');
    EXPECT_FALSE(protocol::v8::ReadPayload(wire, limit + 1, error));
    EXPECT_THROW(
        protocol::v8::WritePayload(execution_contract::ExecutionPayload{schema, std::string(limit + 1, 'x')}, &wire),
        std::invalid_argument
    );
}

TEST(ExecutionCodecTest, DeliveryFailurePreservesFactsAndRejectsContradictoryProof)
{
    task_stream::v8::DeliveryOutcome wire;
    const TaskReport report{
        execution_contract::ExecutionFailure{
            execution_contract::ExecutionCode::kUnavailable, "独立诊断", 17,
            execution_contract::ExecutionFact::kNotStarted
        },
        "接纳前拒绝"
    };
    protocol::v8::WriteTaskReport("request", {}, {}, {}, report, &wire);
    auto decoded = protocol::v8::ReadTaskReport(wire, "request", {}, {}, 0);
    EXPECT_EQ(decoded.Code(), execution_contract::ExecutionCode::kUnavailable);
    EXPECT_TRUE(decoded.WasNotStarted());
    EXPECT_EQ(std::get<execution_contract::ExecutionFailure>(decoded.value).externalCode, 17);
    EXPECT_EQ(std::get<execution_contract::ExecutionFailure>(decoded.value).diagnostics, "独立诊断");
    wire.mutable_error()->set_execution_may_continue(true);
    auto invalid = protocol::v8::ReadTaskReport(wire, "request", {}, {}, 0);
    EXPECT_EQ(invalid.Code(), execution_contract::ExecutionCode::kInstanceMismatch);
    EXPECT_TRUE(invalid.ExecutionMayContinue());
}

TEST(ExecutionCodecTest, StreamMetadataCarriesLengthAndBindingWithoutBodyOrReference)
{
    const auto bound = Bound();
    const execution_contract::ExecutionAuthorization authorization{
        execution_contract::MakePluginSelection(bound),
        bound.binding,
        bound.request.requestId,
        1000,
        8192,
        4096,
        bound.binding.controlInstanceId
    };
    task_stream::v8::BoundTaskHeader wire;
    protocol::v8::WriteStreamAuthorization(authorization, bound.binding.nodeInstanceId, &wire);
    std::string error;
    auto decoded = protocol::v8::ReadStreamAuthorization(wire, 4096, error);
    ASSERT_TRUE(decoded) << error;
    EXPECT_EQ(decoded->selection, authorization.selection);
    EXPECT_EQ(decoded->binding.taskId, authorization.binding.taskId);
    EXPECT_EQ(decoded->inputBytes, 4096U);
    const auto* fields = wire.call().GetDescriptor();
    EXPECT_EQ(fields->FindFieldByName("input"), nullptr);
    EXPECT_EQ(fields->FindFieldByName("input_payload"), nullptr);
    EXPECT_EQ(fields->FindFieldByName("data_reference"), nullptr);
    EXPECT_FALSE(protocol::v8::ReadStreamAuthorization(wire, 4095, error));
    wire.mutable_call()->set_remaining_timeout_ms(0);
    EXPECT_FALSE(protocol::v8::ReadStreamAuthorization(wire, 4096, error));
}

TEST(ExecutionCodecTest, ChildMetadataFreezesParentSourceAndRejectsInvalidIdentity)
{
    const auto bound = Bound();
    const execution_contract::ChildCallMetadata metadata{
        {execution_contract::MakePluginSelection(bound), bound.request.requestId, 4096, 1000, 8192},
        bound.binding.taskId,
        bound.binding.nodeInstanceId,
        bound.binding.nodeInstanceId,
        bound.binding.pluginInstanceId,
        bound.binding.controlInstanceId
    };
    task_stream::v8::ChildTaskHeader wire;
    protocol::v8::WriteChildMetadata(metadata, bound.binding.controlInstanceId, &wire);
    std::string error;
    const auto decoded = protocol::v8::ReadChildMetadata(wire, 4096, error);
    ASSERT_TRUE(decoded) << error;
    EXPECT_EQ(decoded->call.selection, metadata.call.selection);
    EXPECT_EQ(decoded->call.inputBytes, metadata.call.inputBytes);
    EXPECT_EQ(decoded->callerTaskId, metadata.callerTaskId);
    EXPECT_EQ(decoded->callerPluginInstanceId, metadata.callerPluginInstanceId);
    EXPECT_EQ(decoded->expectedControlInstanceId, metadata.expectedControlInstanceId);
    wire.set_caller_task_id("非法身份");
    EXPECT_FALSE(protocol::v8::ReadChildMetadata(wire, 4096, error));
}

TEST(ExecutionCodecTest, BoundExecutionRequiresCompleteBindingAndRejectsV6)
{
    auto bound = Bound();
    const auto binding = bound.binding;
    execution::v8::ExecuteRequest wire;
    const auto receiver = GenerateUuidV4();
    protocol::v8::WriteInvocation(std::move(bound), receiver, &wire);
    std::string error;
    auto decoded = protocol::v8::ReadInvocation(wire, 1024, error);
    ASSERT_TRUE(decoded) << error;
    if (!decoded) {
        return;
    }
    EXPECT_EQ(decoded->binding.taskId, binding.taskId);
    EXPECT_EQ(decoded->binding.pluginInstanceId, binding.pluginInstanceId);
    wire.mutable_binding()->clear_node_instance_id();
    EXPECT_FALSE(protocol::v8::ReadInvocation(wire, 1024, error));
    wire.mutable_binding()->set_node_instance_id(binding.nodeInstanceId);
    wire.set_protocol_version(6);
    EXPECT_FALSE(protocol::v8::ReadInvocation(wire, 1024, error));
}

TEST(ExecutionCodecTest, PublicationUsesSharedDefinitionAndRetiresSourceFields)
{
    const PluginDefinition definition{
        {"test.plugin", "1.0", std::string(64, 'a')}, "测试插件", {{"solve", {"test.input", 1}, {"test.output", 1}}}, {}
    };
    common::v8::PluginPublication wire;
    protocol::v8::WritePublication(definition, &wire);
    const auto* descriptor = wire.GetDescriptor();
    EXPECT_EQ(descriptor->FindFieldByName("source"), nullptr);
    EXPECT_EQ(descriptor->FindFieldByName("adapter"), nullptr);
    EXPECT_TRUE(descriptor->IsReservedNumber(3));
    EXPECT_TRUE(descriptor->IsReservedNumber(4));
    std::string error;
    const auto decoded = protocol::v8::ReadPublication(wire, error);
    ASSERT_TRUE(decoded) << error;
    if (!decoded) {
        return;
    }
    EXPECT_EQ(*decoded, definition);
    wire.add_operations()->CopyFrom(wire.operations(0));
    EXPECT_FALSE(protocol::v8::ReadPublication(wire, error));
}
TEST(ExecutionCodecTest, ChildRequestDoesNotCarryAnExecutionBinding)
{
    execution_contract::ChildInvocation child;
    child.target = {"test.plugin", "1.0", std::string(64, 'a')};
    child.request = {"child-1", "solve", {"test.input", 1, execution_contract::PayloadEncoding::kJson, "{}"}};
    child.callerTaskId = GenerateUuidV4();
    child.requesterInstanceId = GenerateUuidV4();
    const auto parent = child.callerTaskId;
    task::v8::InvokeChildRequest wire;
    protocol::v8::WriteChildInvocation(std::move(child), GenerateUuidV4(), &wire);
    std::string error;
    auto decoded = protocol::v8::ReadChildInvocation(wire, 1024, error);
    ASSERT_TRUE(decoded) << error;
    if (!decoded) {
        return;
    }
    EXPECT_EQ(decoded->callerTaskId, parent);
    EXPECT_EQ(decoded->request.input.Bytes(), "{}");
    wire.clear_caller_task_id();
    EXPECT_FALSE(protocol::v8::ReadChildInvocation(wire, 1024, error));
}
TEST(ExecutionCodecTest, AuthorizationContainsLengthAndSchemaWithoutPayload)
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
    task::v8::AuthorizeExecutionRequest wire;
    protocol::v8::WriteAuthorization(authorization, GenerateUuidV4(), &wire);
    std::string error;
    const auto decoded = protocol::v8::ReadAuthorization(wire, 123, error);
    ASSERT_TRUE(decoded) << error;
    if (!decoded) {
        return;
    }
    EXPECT_EQ(decoded->selection, authorization.selection);
    EXPECT_EQ(decoded->inputBytes, 123U);
    EXPECT_FALSE(protocol::v8::ReadAuthorization(wire, 122, error));
}

TEST(ExecutionCodecTest, ProgressPreservesRevisionAndRejectsInvalidStage)
{
    execution_contract::ExecutionState state{
        GenerateUuidV4(),
        execution_contract::ExecutionPhase::kAccepted,
        {},
        {},
        execution_contract::ExecutionProgress{"Calculating", 2, 3, 17}
    };
    execution::v8::ExecutionState wire;
    protocol::v8::WriteExecutionState(state, &wire);
    auto decoded = protocol::v8::ReadExecutionState(wire);
    ASSERT_TRUE(decoded && decoded->progress);
    if (!decoded || !decoded->progress) {
        return;
    }
    EXPECT_EQ(decoded->progress->revision, 17U);
    wire.set_progress_stage("");
    EXPECT_FALSE(protocol::v8::ReadExecutionState(wire));
    wire.set_progress_stage(std::string(129, 'x'));
    EXPECT_FALSE(protocol::v8::ReadExecutionState(wire));
}
}  // namespace
}  // namespace dcp
