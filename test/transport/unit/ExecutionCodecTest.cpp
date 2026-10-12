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
    value.request = {"request-1", "solve", {PayloadEncoding::kJson, "{}"}};
    value.binding = {GenerateUuidV4(), GenerateUuidV4(), GenerateUuidV4(), GenerateUuidV4(), GenerateUuidV4()};
    return value;
}
TEST(ExecutionCodecTest, DeliveryReportHasOnlyMetadataAndRejectsLengthOrTargetMismatch)
{
    const auto bound = Bound();
    const auto selection = execution_contract::MakePluginSelection(bound);
    const auto encoding = PayloadEncoding::kJson;
    const auto instance = GenerateUuidV4();
    const TaskReport report{
        TaskDelivered{encoding, 1024 * 1024 + 3, {selection.release, selection.operation, instance}}, "已交付"
    };
    task_stream::v9::DeliveryOutcome wire;
    protocol::v9::WriteTaskReport(bound.request.requestId, selection, encoding, instance, report, &wire);
    const auto* fields = wire.delivered().GetDescriptor();
    EXPECT_EQ(fields->FindFieldByName("data"), nullptr);
    EXPECT_EQ(fields->FindFieldByName("output"), nullptr);
    EXPECT_EQ(fields->FindFieldByName("reference"), nullptr);
    auto decoded = protocol::v9::ReadTaskReport(wire, bound.request.requestId, selection, encoding, 2 * 1024 * 1024);
    ASSERT_TRUE(decoded.IsSucceeded());
    EXPECT_EQ(std::get<TaskDelivered>(decoded.value).bytes, 1024 * 1024 + 3U);
    EXPECT_EQ(std::get<TaskDelivered>(decoded.value).receipt.pluginInstanceId, instance);
    EXPECT_FALSE(protocol::v9::ReadTaskReport(wire, bound.request.requestId, selection, encoding, 1024).IsSucceeded());
    wire.mutable_delivered()->mutable_target()->set_operation("different");
    EXPECT_FALSE(
        protocol::v9::ReadTaskReport(wire, bound.request.requestId, selection, encoding, 2 * 1024 * 1024).IsSucceeded()
    );
}

TEST(ExecutionCodecTest, DeliveryProtocolHasNoSecondBodyOrLegacyExecutionMethods)
{
    const auto* report = task_stream::v9::DeliveryOutcome::descriptor();
    EXPECT_EQ(report->FindFieldByName("data"), nullptr);
    EXPECT_EQ(report->FindFieldByName("input"), nullptr);
    EXPECT_EQ(task::v9::TaskInvocationService::descriptor()->FindMethodByName("InvokeChild"), nullptr);
    EXPECT_NE(task::v9::TaskInvocationService::descriptor()->FindMethodByName("FetchTask"), nullptr);
}

TEST(ExecutionCodecTest, DeliveryFailurePreservesFactsAndRejectsContradictoryProof)
{
    task_stream::v9::DeliveryOutcome wire;
    const TaskReport report{
        execution_contract::ExecutionFailure{
            execution_contract::ExecutionCode::kUnavailable, "独立诊断", 17,
            execution_contract::ExecutionFact::kNotStarted
        },
        "接纳前拒绝"
    };
    protocol::v9::WriteTaskReport("request", {}, {}, {}, report, &wire);
    auto readStatus = protocol::v9::TaskReportReadStatus::kInvalid;
    auto decoded = protocol::v9::ReadTaskReport(wire, "request", {}, {}, 0, &readStatus);
    EXPECT_EQ(readStatus, protocol::v9::TaskReportReadStatus::kValid);
    EXPECT_EQ(decoded.Code(), execution_contract::ExecutionCode::kUnavailable);
    EXPECT_TRUE(decoded.WasNotStarted());
    EXPECT_EQ(std::get<execution_contract::ExecutionFailure>(decoded.value).externalCode, 17);
    EXPECT_EQ(std::get<execution_contract::ExecutionFailure>(decoded.value).diagnostics, "独立诊断");
    wire.mutable_error()->set_execution_may_continue(true);
    auto invalid = protocol::v9::ReadTaskReport(wire, "request", {}, {}, 0, &readStatus);
    EXPECT_EQ(readStatus, protocol::v9::TaskReportReadStatus::kInvalid);
    EXPECT_EQ(invalid.Code(), execution_contract::ExecutionCode::kInstanceMismatch);
    EXPECT_TRUE(invalid.ExecutionMayContinue());
}

TEST(ExecutionCodecTest, UnspecifiedUnknownEncodingAndSchemaFieldsAreRejectedOrRetired)
{
    const auto bound = Bound();
    execution_contract::ExecutionAuthorization metadata{
        execution_contract::MakePluginSelection(bound),
        bound.binding,
        bound.request.requestId,
        1000,
        8192,
        4096,
        bound.binding.controlInstanceId,
        PayloadEncoding::kJson
    };
    task_stream::v9::BoundTaskHeader wire;
    protocol::v9::WriteStreamAuthorization(metadata, bound.binding.nodeInstanceId, &wire);
    std::string error;
    wire.mutable_call()->set_input_encoding(common::v9::PAYLOAD_ENCODING_UNSPECIFIED);
    EXPECT_FALSE(protocol::v9::ReadStreamAuthorization(wire, 4096, error));
    wire.mutable_call()->GetReflection()->SetEnumValue(
        wire.mutable_call(), wire.call().GetDescriptor()->FindFieldByName("input_encoding"), 77
    );
    EXPECT_FALSE(protocol::v9::ReadStreamAuthorization(wire, 4096, error));
    wire.mutable_call()->set_input_encoding(common::v9::JSON);
    auto decoded = protocol::v9::ReadStreamAuthorization(wire, 4096, error);
    ASSERT_TRUE(decoded) << error;
    EXPECT_EQ(decoded->inputEncoding, PayloadEncoding::kJson);
    const auto* descriptor = wire.call().GetDescriptor();
    EXPECT_EQ(descriptor->FindFieldByName("input_schema"), nullptr);
    EXPECT_TRUE(descriptor->IsReservedNumber(2));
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
        bound.binding.controlInstanceId,
        bound.request.input.Encoding()
    };
    task_stream::v9::BoundTaskHeader wire;
    protocol::v9::WriteStreamAuthorization(authorization, bound.binding.nodeInstanceId, &wire);
    std::string error;
    auto decoded = protocol::v9::ReadStreamAuthorization(wire, 4096, error);
    ASSERT_TRUE(decoded) << error;
    EXPECT_EQ(decoded->selection, authorization.selection);
    EXPECT_EQ(decoded->binding.taskId, authorization.binding.taskId);
    EXPECT_EQ(decoded->inputBytes, 4096U);
    const auto* fields = wire.call().GetDescriptor();
    EXPECT_EQ(fields->FindFieldByName("input"), nullptr);
    EXPECT_EQ(fields->FindFieldByName("input_payload"), nullptr);
    EXPECT_EQ(fields->FindFieldByName("data_reference"), nullptr);
    EXPECT_FALSE(protocol::v9::ReadStreamAuthorization(wire, 4095, error));
    wire.mutable_call()->set_remaining_timeout_ms(0);
    EXPECT_FALSE(protocol::v9::ReadStreamAuthorization(wire, 4096, error));
}

TEST(ExecutionCodecTest, ChildMetadataFreezesParentSourceAndRejectsInvalidIdentity)
{
    const auto bound = Bound();
    const execution_contract::ChildCallMetadata metadata{
        {execution_contract::MakePluginSelection(bound), bound.request.requestId, 4096, 1000, 8192,
         bound.request.input.Encoding()},
        bound.binding.taskId,
        bound.binding.nodeInstanceId,
        bound.binding.nodeInstanceId,
        bound.binding.pluginInstanceId,
        bound.binding.controlInstanceId
    };
    task_stream::v9::ChildTaskHeader wire;
    protocol::v9::WriteChildMetadata(metadata, bound.binding.controlInstanceId, &wire);
    std::string error;
    const auto decoded = protocol::v9::ReadChildMetadata(wire, 4096, error);
    ASSERT_TRUE(decoded) << error;
    EXPECT_EQ(decoded->call.selection, metadata.call.selection);
    EXPECT_EQ(decoded->call.inputBytes, metadata.call.inputBytes);
    EXPECT_EQ(decoded->callerTaskId, metadata.callerTaskId);
    EXPECT_EQ(decoded->callerPluginInstanceId, metadata.callerPluginInstanceId);
    EXPECT_EQ(decoded->expectedControlInstanceId, metadata.expectedControlInstanceId);
    wire.set_caller_task_id("非法身份");
    EXPECT_FALSE(protocol::v9::ReadChildMetadata(wire, 4096, error));
}

TEST(ExecutionCodecTest, BoundExecutionRequiresCompleteBindingAndRejectsV6)
{
    auto bound = Bound();
    const auto binding = bound.binding;
    task::v9::AuthorizeExecutionRequest wire;
    const execution_contract::ExecutionAuthorization metadata{
        execution_contract::MakePluginSelection(bound),
        binding,
        bound.request.requestId,
        bound.remainingTimeoutMs,
        bound.maxResultBytes,
        2,
        binding.pluginInstanceId,
        PayloadEncoding::kJson
    };
    const auto receiver = GenerateUuidV4();
    protocol::v9::WriteAuthorization(metadata, receiver, &wire);
    std::string error;
    auto decoded = protocol::v9::ReadAuthorization(wire, 1024, error);
    ASSERT_TRUE(decoded) << error;
    if (!decoded) {
        return;
    }
    EXPECT_EQ(decoded->binding.taskId, binding.taskId);
    EXPECT_EQ(decoded->binding.pluginInstanceId, binding.pluginInstanceId);
    wire.mutable_binding()->clear_node_instance_id();
    EXPECT_FALSE(protocol::v9::ReadAuthorization(wire, 1024, error));
    wire.mutable_binding()->set_node_instance_id(binding.nodeInstanceId);
    wire.set_protocol_version(6);
    EXPECT_FALSE(protocol::v9::ReadAuthorization(wire, 1024, error));
}

TEST(ExecutionCodecTest, PublicationUsesSharedDefinitionAndRetiresSourceFields)
{
    const PluginDefinition definition{
        {"test.plugin", "1.0", std::string(64, 'a')},
        "测试插件",
        {{"solve", PayloadEncoding::kJson, PayloadEncoding::kJson}},
        {}
    };
    common::v9::PluginPublication wire;
    protocol::v9::WritePublication(definition, &wire);
    const auto* descriptor = wire.GetDescriptor();
    EXPECT_EQ(descriptor->FindFieldByName("source"), nullptr);
    EXPECT_EQ(descriptor->FindFieldByName("adapter"), nullptr);
    EXPECT_TRUE(descriptor->IsReservedNumber(3));
    EXPECT_TRUE(descriptor->IsReservedNumber(4));
    std::string error;
    const auto decoded = protocol::v9::ReadPublication(wire, error);
    ASSERT_TRUE(decoded) << error;
    if (!decoded) {
        return;
    }
    EXPECT_EQ(*decoded, definition);
    wire.add_operations()->CopyFrom(wire.operations(0));
    EXPECT_FALSE(protocol::v9::ReadPublication(wire, error));
}
TEST(ExecutionCodecTest, ChildRequestDoesNotCarryAnExecutionBinding)
{
    execution_contract::ChildCallMetadata child;
    child.call = {{{"test.plugin", {}, {}}, "solve"}, "child-1", 2, 1000, 8192, PayloadEncoding::kUnspecified};
    child.callerTaskId = GenerateUuidV4();
    child.requesterInstanceId = GenerateUuidV4();
    child.expectedNodeInstanceId = GenerateUuidV4();
    child.callerPluginInstanceId = child.requesterInstanceId;
    const auto parent = child.callerTaskId;
    task_stream::v9::ChildTaskHeader wire;
    protocol::v9::WriteChildMetadata(child, GenerateUuidV4(), &wire);
    std::string error;
    auto decoded = protocol::v9::ReadChildMetadata(wire, 1024, error);
    ASSERT_TRUE(decoded) << error;
    if (!decoded) {
        return;
    }
    EXPECT_EQ(decoded->callerTaskId, parent);
    EXPECT_EQ(decoded->call.inputBytes, 2U);
    EXPECT_TRUE(decoded->call.selection.release.version.empty());
    EXPECT_EQ(wire.GetDescriptor()->FindFieldByName("binding"), nullptr);
    wire.clear_caller_task_id();
    EXPECT_FALSE(protocol::v9::ReadChildMetadata(wire, 1024, error));
}
TEST(ExecutionCodecTest, AuthorizationContainsLengthAndEncodingWithoutPayload)
{
    auto bound = Bound();
    execution_contract::ExecutionAuthorization authorization{
        execution_contract::MakePluginSelection(bound),
        bound.binding,
        bound.request.requestId,
        bound.remainingTimeoutMs,
        bound.maxResultBytes,
        123,
        GenerateUuidV4(),
        bound.request.input.Encoding()
    };
    task::v9::AuthorizeExecutionRequest wire;
    protocol::v9::WriteAuthorization(authorization, GenerateUuidV4(), &wire);
    std::string error;
    const auto decoded = protocol::v9::ReadAuthorization(wire, 123, error);
    ASSERT_TRUE(decoded) << error;
    if (!decoded) {
        return;
    }
    EXPECT_EQ(decoded->selection, authorization.selection);
    EXPECT_EQ(decoded->inputBytes, 123U);
    EXPECT_FALSE(protocol::v9::ReadAuthorization(wire, 122, error));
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
    execution::v9::ExecutionState wire;
    protocol::v9::WriteExecutionState(state, &wire);
    auto decoded = protocol::v9::ReadExecutionState(wire);
    ASSERT_TRUE(decoded && decoded->progress);
    if (!decoded || !decoded->progress) {
        return;
    }
    EXPECT_EQ(decoded->progress->revision, 17U);
    wire.set_progress_stage("");
    EXPECT_FALSE(protocol::v9::ReadExecutionState(wire));
    wire.set_progress_stage(std::string(129, 'x'));
    EXPECT_FALSE(protocol::v9::ReadExecutionState(wire));
}
}  // namespace
}  // namespace dcp
