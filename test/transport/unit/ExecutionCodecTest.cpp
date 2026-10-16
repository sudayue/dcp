#include <stdexcept>
#include <string>
#include <type_traits>

#include <gtest/gtest.h>

#include "contracts/ValueFormat.h"
#include "infra/identity/Uuid.h"
#include "task_execution.pb.h"
#include "transport/ExecutionCodec.h"

namespace dcp {
namespace {
TEST(ExecutionCodecTest, BinaryEncodingRoundTripsThroughThePublicV10Contract)
{
    EXPECT_EQ(protocol::v10::WritePayloadEncoding(PayloadEncoding::kBinary), execution::v10::BINARY);
    EXPECT_EQ(protocol::v10::ReadPayloadEncoding(execution::v10::BINARY), PayloadEncoding::kBinary);
}

execution_contract::BoundExecution Bound()
{
    execution_contract::BoundExecution value;
    value.target = {"test.plugin", "1.0", std::string(64, 'a')};
    value.request = {"request-1", "solve", PayloadEncoding::kJson, "{}"};
    value.binding = {GenerateUuidV4(), GenerateUuidV4(), GenerateUuidV4(), GenerateUuidV4(), GenerateUuidV4()};
    return value;
}
TEST(ExecutionCodecTest, DeliveryReportHasOnlyMetadataAndRejectsLengthOrTargetMismatch)
{
    const auto bound = Bound();
    const auto selection = dcp::PluginSelection{bound.target, bound.request.operation};
    const auto encoding = PayloadEncoding::kJson;
    const auto instance = GenerateUuidV4();
    const TaskReport report{
        TaskDelivered{encoding, 1024 * 1024 + 3, {selection.release, selection.operation, instance}}, "已交付"
    };
    task::v10::DeliveryOutcome wire;
    protocol::v10::WriteTaskReport(bound.request.requestId, selection, encoding, instance, report, &wire);
    const auto* fields = wire.delivered().GetDescriptor();
    EXPECT_EQ(fields->FindFieldByName("data"), nullptr);
    EXPECT_EQ(fields->FindFieldByName("output"), nullptr);
    EXPECT_EQ(fields->FindFieldByName("reference"), nullptr);
    auto decoded = protocol::v10::ReadTaskReport(wire, bound.request.requestId, selection, encoding, 2 * 1024 * 1024);
    ASSERT_TRUE(decoded.IsSucceeded());
    EXPECT_EQ(std::get<TaskDelivered>(decoded.value).size, 1024 * 1024 + 3U);
    EXPECT_EQ(std::get<TaskDelivered>(decoded.value).receipt.pluginInstanceId, instance);
    EXPECT_FALSE(protocol::v10::ReadTaskReport(wire, bound.request.requestId, selection, encoding, 1024).IsSucceeded());
    wire.mutable_delivered()->mutable_target()->set_operation("different");
    EXPECT_FALSE(
        protocol::v10::ReadTaskReport(wire, bound.request.requestId, selection, encoding, 2 * 1024 * 1024).IsSucceeded()
    );
}

TEST(ExecutionCodecTest, DeliveryProtocolHasNoSecondBodyOrLegacyExecutionMethods)
{
    const auto* report = task::v10::DeliveryOutcome::descriptor();
    EXPECT_EQ(report->FindFieldByName("data"), nullptr);
    EXPECT_EQ(report->FindFieldByName("input"), nullptr);
    EXPECT_EQ(report->FindFieldByName("protocol_version"), nullptr);
    EXPECT_EQ(task::v10::TaskStreamFrame::descriptor()->FindFieldByName("request_id"), nullptr);
    EXPECT_EQ(task::v10::PayloadHeader::descriptor()->FindFieldByName("encoding"), nullptr);
    EXPECT_EQ(task::v10::PluginTaskService::descriptor()->FindMethodByName("InvokeChild"), nullptr);
    EXPECT_NE(task::v10::PluginTaskService::descriptor()->FindMethodByName("FetchTask"), nullptr);
}

TEST(ExecutionCodecTest, DeliveryFailurePreservesFactsAndRejectsUnknownFact)
{
    task::v10::DeliveryOutcome wire;
    const TaskReport report{
        execution_contract::ExecutionFailure{
            execution_contract::ExecutionCode::kUnavailable, "独立诊断", 17,
            execution_contract::ExecutionFact::kNotStarted
        },
        "接纳前拒绝"
    };
    protocol::v10::WriteTaskReport("request", {}, {}, {}, report, &wire);
    auto readStatus = protocol::v10::TaskReportReadStatus::kInvalid;
    auto decoded = protocol::v10::ReadTaskReport(wire, "request", {}, {}, 0, &readStatus);
    EXPECT_EQ(readStatus, protocol::v10::TaskReportReadStatus::kValid);
    EXPECT_EQ(decoded.Code(), execution_contract::ExecutionCode::kUnavailable);
    EXPECT_TRUE(decoded.WasNotStarted());
    EXPECT_EQ(std::get<execution_contract::ExecutionFailure>(decoded.value).externalCode, 17);
    EXPECT_EQ(std::get<execution_contract::ExecutionFailure>(decoded.value).diagnostics, "独立诊断");
    wire.mutable_error()->GetReflection()->SetEnumValue(
        wire.mutable_error(), wire.error().GetDescriptor()->FindFieldByName("fact"), 77
    );
    auto invalid = protocol::v10::ReadTaskReport(wire, "request", {}, {}, 0, &readStatus);
    EXPECT_EQ(readStatus, protocol::v10::TaskReportReadStatus::kInvalid);
    EXPECT_EQ(invalid.Code(), execution_contract::ExecutionCode::kInstanceMismatch);
    EXPECT_TRUE(invalid.ExecutionMayContinue());
}

TEST(ExecutionCodecTest, UnspecifiedUnknownEncodingAndSchemaFieldsAreRejectedOrRetired)
{
    const auto bound = Bound();
    execution_contract::ExecutionAuthorization metadata{
        dcp::PluginSelection{bound.target, bound.request.operation},
        bound.binding,
        bound.request.requestId,
        1000,
        8192,
        4096,
        bound.binding.controlInstanceId,
        PayloadEncoding::kJson
    };
    task::v10::BoundTaskHeader wire;
    protocol::v10::WriteStreamAuthorization(metadata, bound.binding.nodeInstanceId, &wire);
    std::string error;
    wire.mutable_call()->set_input_encoding(execution::v10::PAYLOAD_ENCODING_UNSPECIFIED);
    EXPECT_FALSE(protocol::v10::ReadStreamAuthorization(wire, 4096, error));
    wire.mutable_call()->GetReflection()->SetEnumValue(
        wire.mutable_call(), wire.call().GetDescriptor()->FindFieldByName("input_encoding"), 77
    );
    task::v10::BoundTaskHeader unknownEncoding;
    ASSERT_TRUE(unknownEncoding.ParseFromString(wire.SerializeAsString()));
    EXPECT_FALSE(protocol::v10::ReadStreamAuthorization(unknownEncoding, 4096, error));
    wire.mutable_call()->set_input_encoding(execution::v10::JSON);
    auto decoded = protocol::v10::ReadStreamAuthorization(wire, 4096, error);
    if (!decoded) {
        FAIL() << error;
    }
    EXPECT_EQ(decoded->inputEncoding, PayloadEncoding::kJson);
    const auto* descriptor = wire.call().GetDescriptor();
    EXPECT_EQ(descriptor->FindFieldByName("input_schema"), nullptr);
    EXPECT_EQ(descriptor->FindFieldByNumber(2), nullptr);
    EXPECT_EQ(descriptor->FindFieldByName("protocol_version"), nullptr);
}

TEST(ExecutionCodecTest, StreamMetadataCarriesLengthAndBindingWithoutBodyOrReference)
{
    const auto bound = Bound();
    const execution_contract::ExecutionAuthorization authorization{
        dcp::PluginSelection{bound.target, bound.request.operation},
        bound.binding,
        bound.request.requestId,
        1000,
        8192,
        4096,
        bound.binding.controlInstanceId,
        bound.request.inputEncoding
    };
    task::v10::BoundTaskHeader wire;
    protocol::v10::WriteStreamAuthorization(authorization, bound.binding.nodeInstanceId, &wire);
    std::string error;
    auto decoded = protocol::v10::ReadStreamAuthorization(wire, 4096, error);
    if (!decoded) {
        FAIL() << error;
    }
    EXPECT_EQ(decoded->selection, authorization.selection);
    EXPECT_EQ(decoded->binding.taskId, authorization.binding.taskId);
    EXPECT_EQ(decoded->inputSize, 4096U);
    const auto* fields = wire.call().GetDescriptor();
    EXPECT_EQ(fields->FindFieldByName("input"), nullptr);
    EXPECT_EQ(fields->FindFieldByName("input_payload"), nullptr);
    EXPECT_EQ(fields->FindFieldByName("data_reference"), nullptr);
    EXPECT_FALSE(protocol::v10::ReadStreamAuthorization(wire, 4095, error));
    wire.mutable_call()->set_remaining_timeout(0);
    EXPECT_FALSE(protocol::v10::ReadStreamAuthorization(wire, 4096, error));
}

TEST(ExecutionCodecTest, ChildMetadataFreezesParentSourceAndRejectsInvalidIdentity)
{
    const auto bound = Bound();
    const PluginOperationRef selection{bound.target.pluginId, bound.request.operation};
    const execution_contract::ChildCallMetadata metadata{
        {selection, bound.request.requestId, 4096, 1000, 8192, std::nullopt},
        bound.binding.taskId,
        bound.binding.nodeInstanceId,
        bound.binding.nodeInstanceId,
        bound.binding.pluginInstanceId,
        bound.binding.controlInstanceId
    };
    workflow::v10::ChildTaskHeader wire;
    protocol::v10::WriteChildMetadata(metadata, bound.binding.controlInstanceId, &wire);
    std::string error;
    const auto decoded = protocol::v10::ReadChildMetadata(wire, 4096, error);
    if (!decoded) {
        FAIL() << error;
    }
    EXPECT_EQ(decoded->call.operation, metadata.call.operation);
    EXPECT_EQ(decoded->call.inputSize, metadata.call.inputSize);
    EXPECT_EQ(decoded->callerTaskId, metadata.callerTaskId);
    EXPECT_EQ(decoded->callerPluginInstanceId, metadata.callerPluginInstanceId);
    EXPECT_TRUE(decoded->expectedControlInstanceId.empty());
    EXPECT_EQ(wire.expected_instance_id(), bound.binding.controlInstanceId);
    wire.set_caller_task_id("非法身份");
    EXPECT_FALSE(protocol::v10::ReadChildMetadata(wire, 4096, error));
}

TEST(ExecutionCodecTest, BoundExecutionRequiresCompleteBindingAndRejectsInvalidInstance)
{
    auto bound = Bound();
    const auto binding = bound.binding;
    task::v10::BoundTaskHeader wire;
    const execution_contract::ExecutionAuthorization metadata{
        dcp::PluginSelection{bound.target, bound.request.operation},
        binding,
        bound.request.requestId,
        bound.remainingTimeout,
        bound.maxResultSize,
        2,
        binding.pluginInstanceId,
        PayloadEncoding::kJson
    };
    const auto receiver = GenerateUuidV4();
    protocol::v10::WriteStreamAuthorization(metadata, receiver, &wire);
    std::string error;
    auto decoded = protocol::v10::ReadStreamAuthorization(wire, 1024, error);
    ASSERT_TRUE(decoded) << error;
    if (!decoded) {
        return;
    }
    EXPECT_EQ(decoded->binding.taskId, binding.taskId);
    EXPECT_EQ(decoded->binding.pluginInstanceId, binding.pluginInstanceId);
    wire.mutable_binding()->clear_node_instance_id();
    EXPECT_FALSE(protocol::v10::ReadStreamAuthorization(wire, 1024, error));
    wire.mutable_binding()->set_node_instance_id("非法实例标识");
    EXPECT_FALSE(protocol::v10::ReadStreamAuthorization(wire, 1024, error));
}

TEST(ExecutionCodecTest, PublicationUsesSharedDefinitionAndRetiresSourceFields)
{
    const PluginDefinition definition{
        {"test.plugin", "1.0", std::string(64, 'a')},
        "测试插件",
        {{"solve", PayloadEncoding::kJson, PayloadEncoding::kJson}},
        {}
    };
    common::v10::PluginInstanceAdvertisement wire;
    protocol::v10::WriteInstanceAdvertisement(
        {Bound().binding.pluginInstanceId,
         "127.0.0.1:9200",
         "编解码测试",
         {definition, {{{definition.operations.front().name, 1, 1}}, 1}}},
        &wire
    );
    const auto* descriptor = wire.plugin().definition().GetDescriptor();
    EXPECT_EQ(descriptor->FindFieldByName("source"), nullptr);
    EXPECT_EQ(descriptor->FindFieldByName("adapter"), nullptr);
    EXPECT_EQ(descriptor->FindFieldByNumber(3), nullptr);
    EXPECT_EQ(descriptor->FindFieldByNumber(4), nullptr);
    std::string error;
    const auto decoded = protocol::v10::ReadInstanceAdvertisement(wire, error);
    ASSERT_TRUE(decoded) << error;
    if (!decoded) {
        return;
    }
    EXPECT_EQ(decoded->advertisement.definition, definition);
    wire.mutable_plugin()->mutable_definition()->add_operations()->CopyFrom(wire.plugin().definition().operations(0));
    const auto duplicate = protocol::v10::ReadInstanceAdvertisement(wire, error);
    ASSERT_TRUE(duplicate);
    EXPECT_TRUE(duplicate->advertisement.Validate());
}
TEST(ExecutionCodecTest, ChildRequestDoesNotCarryAnExecutionBinding)
{
    execution_contract::ChildCallMetadata child;
    child.call = {{"test.plugin", "solve"}, "child-1", 2, 1000, 8192, std::nullopt};
    child.callerTaskId = GenerateUuidV4();
    child.requesterInstanceId = GenerateUuidV4();
    child.expectedNodeInstanceId = GenerateUuidV4();
    child.callerPluginInstanceId = child.requesterInstanceId;
    const auto parent = child.callerTaskId;
    workflow::v10::ChildTaskHeader wire;
    protocol::v10::WriteChildMetadata(child, GenerateUuidV4(), &wire);
    std::string error;
    auto decoded = protocol::v10::ReadChildMetadata(wire, 1024, error);
    ASSERT_TRUE(decoded) << error;
    if (!decoded) {
        return;
    }
    EXPECT_EQ(decoded->callerTaskId, parent);
    EXPECT_EQ(decoded->call.inputSize, 2U);
    EXPECT_EQ(decoded->call.operation.pluginId, wire.plugin_id());
    EXPECT_FALSE(decoded->call.inputEncoding);
    EXPECT_EQ(wire.GetDescriptor()->FindFieldByName("binding"), nullptr);
    wire.clear_caller_task_id();
    EXPECT_FALSE(protocol::v10::ReadChildMetadata(wire, 1024, error));
}
TEST(ExecutionCodecTest, AuthorizationContainsLengthAndEncodingWithoutPayload)
{
    auto bound = Bound();
    execution_contract::ExecutionAuthorization authorization{
        dcp::PluginSelection{bound.target, bound.request.operation},
        bound.binding,
        bound.request.requestId,
        bound.remainingTimeout,
        bound.maxResultSize,
        123,
        GenerateUuidV4(),
        bound.request.inputEncoding
    };
    task::v10::BoundTaskHeader wire;
    protocol::v10::WriteStreamAuthorization(authorization, GenerateUuidV4(), &wire);
    std::string error;
    const auto decoded = protocol::v10::ReadStreamAuthorization(wire, 123, error);
    ASSERT_TRUE(decoded) << error;
    if (!decoded) {
        return;
    }
    EXPECT_EQ(decoded->selection, authorization.selection);
    EXPECT_EQ(decoded->inputSize, 123U);
    EXPECT_FALSE(protocol::v10::ReadStreamAuthorization(wire, 122, error));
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
    execution::v10::ExecutionState wire;
    protocol::v10::WriteExecutionState(state, &wire);
    auto decoded = protocol::v10::ReadExecutionState(wire);
    ASSERT_TRUE(decoded && decoded->progress);
    if (!decoded || !decoded->progress) {
        return;
    }
    EXPECT_EQ(decoded->progress->revision, 17U);
    wire.set_progress_stage("");
    EXPECT_FALSE(protocol::v10::ReadExecutionState(wire));
    wire.set_progress_stage(std::string(129, 'x'));
    EXPECT_FALSE(protocol::v10::ReadExecutionState(wire));
}
TEST(ExecutionCodecTest, QueryFailuresRejectInvalidErrorsWithoutInventingExecutionFacts)
{
    task::v10::QueryTaskDeliveryResponse response;
    execution_contract::ExecutionFailure failure;
    std::string message;
    EXPECT_FALSE(protocol::v10::ReadTaskDeliveryResponse(response, failure, message));
    EXPECT_EQ(failure.fact, execution_contract::ExecutionFact::kMayContinue);
    response.set_state(task::v10::AUTHORIZED);
    EXPECT_EQ(protocol::v10::ReadTaskDeliveryResponse(response, failure, message), task::v10::AUTHORIZED);
    response.set_state(static_cast<task::v10::TaskDeliveryState>(77));
    EXPECT_FALSE(protocol::v10::ReadTaskDeliveryResponse(response, failure, message));
    protocol::v10::WriteExecutionError(
        {execution_contract::ExecutionCode::kInstanceMismatch, {}, 17, execution_contract::ExecutionFact::kNotStarted},
        "旧接收实例", response.mutable_error()
    );
    EXPECT_FALSE(protocol::v10::ReadTaskDeliveryResponse(response, failure, message));
    EXPECT_EQ(failure.code, execution_contract::ExecutionCode::kInstanceMismatch);
    EXPECT_EQ(failure.fact, execution_contract::ExecutionFact::kMayContinue);
    EXPECT_EQ(message, "旧接收实例");
    const auto valid = response.error();
    for (const auto code :
         {execution::v10::ExecutionError::SUCCEEDED, execution::v10::ExecutionError::CODE_UNSPECIFIED,
          static_cast<execution::v10::ExecutionError::Code>(77)}) {
        *response.mutable_error() = valid;
        response.mutable_error()->set_code(code);
        EXPECT_FALSE(protocol::v10::ReadExecutionError(response.error(), failure, message));
    }
    *response.mutable_error() = valid;
    response.mutable_error()->set_message(std::string(protocol::v10::kMaxMessageBytes + 1, 'm'));
    EXPECT_FALSE(protocol::v10::ReadExecutionError(response.error(), failure, message));
    *response.mutable_error() = valid;
    response.mutable_error()->set_diagnostics(std::string(protocol::v10::kMaxDiagnosticBytes + 1, 'd'));
    EXPECT_FALSE(protocol::v10::ReadExecutionError(response.error(), failure, message));
}

TEST(ExecutionCodecTest, StateQueriesDistinguishUnknownErrorsAndMalformedResponses)
{
    const auto taskId = GenerateUuidV4();
    execution::v10::ExecutionStateResponse response;
    std::string error;
    EXPECT_FALSE(protocol::v10::ReadExecutionStateResponse(response, taskId, error));
    EXPECT_FALSE(error.empty());
    response.set_unknown(false);
    EXPECT_FALSE(protocol::v10::ReadExecutionStateResponse(response, taskId, error));
    EXPECT_FALSE(error.empty());
    response.set_unknown(true);
    EXPECT_FALSE(protocol::v10::ReadExecutionStateResponse(response, taskId, error));
    EXPECT_TRUE(error.empty());
    protocol::v10::WriteExecutionError(
        {execution_contract::ExecutionCode::kInstanceMismatch, {}, {}, execution_contract::ExecutionFact::kMayContinue},
        "实例已换代", response.mutable_error()
    );
    EXPECT_FALSE(protocol::v10::ReadExecutionStateResponse(response, taskId, error));
    EXPECT_NE(error.find("INSTANCE_MISMATCH"), std::string::npos);
    protocol::v10::WriteExecutionState(
        {taskId, execution_contract::ExecutionPhase::kDrained, {}, {}, {}}, response.mutable_state()
    );
    EXPECT_TRUE(protocol::v10::ReadExecutionStateResponse(response, taskId, error));
    EXPECT_TRUE(error.empty());
    response.mutable_state()->set_task_id(GenerateUuidV4());
    EXPECT_FALSE(protocol::v10::ReadExecutionStateResponse(response, taskId, error));
}
}  // namespace
TEST(ExecutionCodecTest, ErrorWriterRejectsUnknownCodeWithoutEnumRoundTrip)
{
    execution::v10::ExecutionError wire;
    execution_contract::ExecutionFailure invalid;
    invalid.code = static_cast<execution_contract::ExecutionCode>(999);
    EXPECT_THROW(protocol::v10::WriteExecutionError(invalid, "错误", &wire), std::invalid_argument);
    invalid.code = execution_contract::ExecutionCode::kSucceeded;
    EXPECT_THROW(protocol::v10::WriteExecutionError(invalid, "错误", &wire), std::invalid_argument);
}

}  // namespace dcp
