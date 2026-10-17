#include <stdexcept>
#include <string>
#include <type_traits>

#include <gtest/gtest.h>

#include "contracts/ValueFormat.h"
#include "infra/identity/Uuid.h"
#include "task_execution.pb.h"
#include "transport/ExecutionCodec.h"
#include "transport/TaskExecution.h"

namespace dcp {
namespace {
TEST(ExecutionCodecTest, BinaryEncodingRoundTripsThroughThePublicV12Contract)
{
    EXPECT_EQ(protocol::v12::WritePayloadEncoding(PayloadEncoding::kBinary), execution::v12::BINARY);
    EXPECT_EQ(protocol::v12::ReadPayloadEncoding(execution::v12::BINARY), PayloadEncoding::kBinary);
}

TEST(ExecutionCodecTest, PublicV12RetiresReleaseAndBodyDigestFields)
{
    const auto* target = execution::v12::ExecutionTarget::descriptor();
    EXPECT_EQ(target->FindFieldByName("package_digest"), nullptr);
    EXPECT_TRUE(target->IsReservedNumber(3));
    const auto* publication = common::v12::PluginPublication::descriptor();
    EXPECT_EQ(publication->FindFieldByName("package_digest"), nullptr);
    EXPECT_TRUE(publication->IsReservedNumber(6));
    const auto* body = task::v12::PayloadHeader::descriptor();
    EXPECT_EQ(body->FindFieldByName("sha256"), nullptr);
    EXPECT_TRUE(body->IsReservedNumber(3));
}

execution_contract::ExecutionAssignment Assignment()
{
    return {
        {{"test.plugin", "1.0"}, "solve"},
        {GenerateUuidV4(), GenerateUuidV4(), GenerateUuidV4(), GenerateUuidV4(), GenerateUuidV4()},
        "request-1",
        2,
        8192
    };
}
TEST(ExecutionCodecTest, DeliveryReportHasOnlyMetadataAndRejectsLengthOrTargetMismatch)
{
    const auto bound = Assignment();
    const auto selection = dcp::PluginSelection{bound.selection.release, bound.selection.operation};
    const auto encoding = PayloadEncoding::kJson;
    const auto instance = GenerateUuidV4();
    const TaskReport report{
        TaskDelivered{encoding, 1024 * 1024 + 3, {selection.release, selection.operation, instance}}, "已交付"
    };
    task::v12::DeliveryOutcome wire;
    protocol::v12::WriteTaskReport(bound.requestId, selection, encoding, instance, report, &wire);
    const auto* fields = wire.delivered().GetDescriptor();
    EXPECT_EQ(fields->FindFieldByName("data"), nullptr);
    EXPECT_EQ(fields->FindFieldByName("output"), nullptr);
    EXPECT_EQ(fields->FindFieldByName("reference"), nullptr);
    auto decoded = protocol::v12::ReadTaskReport(wire, bound.requestId, selection, encoding, 2 * 1024 * 1024);
    ASSERT_TRUE(decoded.IsSucceeded());
    EXPECT_EQ(std::get<TaskDelivered>(decoded.value).size, 1024 * 1024 + 3U);
    EXPECT_EQ(std::get<TaskDelivered>(decoded.value).receipt.pluginInstanceId, instance);
    EXPECT_FALSE(protocol::v12::ReadTaskReport(wire, bound.requestId, selection, encoding, 1024).IsSucceeded());
    wire.mutable_delivered()->mutable_target()->set_operation("different");
    EXPECT_FALSE(
        protocol::v12::ReadTaskReport(wire, bound.requestId, selection, encoding, 2 * 1024 * 1024).IsSucceeded()
    );
}

TEST(ExecutionCodecTest, DeliveryProtocolHasNoSecondBodyOrLegacyExecutionMethods)
{
    const auto* report = task::v12::DeliveryOutcome::descriptor();
    EXPECT_EQ(report->FindFieldByName("data"), nullptr);
    EXPECT_EQ(report->FindFieldByName("input"), nullptr);
    EXPECT_EQ(report->FindFieldByName("protocol_version"), nullptr);
    EXPECT_EQ(task::v12::TaskStreamFrame::descriptor()->FindFieldByName("request_id"), nullptr);
    EXPECT_EQ(task::v12::PayloadHeader::descriptor()->FindFieldByName("encoding"), nullptr);
    EXPECT_EQ(task::v12::PluginTaskService::descriptor()->FindMethodByName("InvokeChild"), nullptr);
    EXPECT_EQ(task::v12::PluginTaskService::descriptor()->FindMethodByName("FetchTask"), nullptr);
    EXPECT_NE(task::v12::PluginExecutionService::descriptor()->FindMethodByName("ExecuteTask"), nullptr);
}

TEST(ExecutionCodecTest, DeliveryFailurePreservesFactsAndRejectsUnknownFact)
{
    task::v12::DeliveryOutcome wire;
    const TaskReport report{
        execution_contract::ExecutionFailure{
            execution_contract::ExecutionCode::kUnavailable, "独立诊断", 17,
            execution_contract::ExecutionFact::kNotStarted
        },
        "接纳前拒绝"
    };
    protocol::v12::WriteTaskReport("request", {}, {}, {}, report, &wire);
    auto readStatus = protocol::v12::TaskReportReadStatus::kInvalid;
    auto decoded = protocol::v12::ReadTaskReport(wire, "request", {}, {}, 0, &readStatus);
    EXPECT_EQ(readStatus, protocol::v12::TaskReportReadStatus::kValid);
    EXPECT_EQ(decoded.Code(), execution_contract::ExecutionCode::kUnavailable);
    EXPECT_TRUE(decoded.WasNotStarted());
    EXPECT_EQ(std::get<execution_contract::ExecutionFailure>(decoded.value).externalCode, 17);
    EXPECT_EQ(std::get<execution_contract::ExecutionFailure>(decoded.value).diagnostics, "独立诊断");
    wire.mutable_error()->GetReflection()->SetEnumValue(
        wire.mutable_error(), wire.error().GetDescriptor()->FindFieldByName("fact"), 77
    );
    auto invalid = protocol::v12::ReadTaskReport(wire, "request", {}, {}, 0, &readStatus);
    EXPECT_EQ(readStatus, protocol::v12::TaskReportReadStatus::kInvalid);
    EXPECT_EQ(invalid.Code(), execution_contract::ExecutionCode::kInstanceMismatch);
    EXPECT_TRUE(invalid.ExecutionMayContinue());
}

TEST(ExecutionCodecTest, AssignmentCarriesOnlyFrozenTaskFactsAndRejectsInvalidBoundaries)
{
    auto bound = Assignment();
    bound.inputSize = 4096;
    task::v12::TaskAssignment wire;
    protocol::v12::WriteAssignment(bound, std::chrono::steady_clock::now() + std::chrono::seconds(1), &wire);
    std::string error;
    const auto decoded = protocol::v12::ReadAssignment(wire, 4096, error);
    ASSERT_TRUE(decoded) << error;
    EXPECT_EQ(decoded->selection, bound.selection);
    EXPECT_EQ(decoded->binding.taskId, bound.binding.taskId);
    EXPECT_EQ(decoded->inputSize, 4096U);
    EXPECT_EQ(decoded->maxResultSize, 8192U);
    for (const auto* field :
         {"input_encoding", "call", "input_schema", "protocol_version", "input_payload", "data_reference"}) {
        EXPECT_EQ(wire.GetDescriptor()->FindFieldByName(field), nullptr);
    }
    EXPECT_FALSE(protocol::v12::ReadAssignment(wire, 4095, error));
    wire.set_remaining_timeout(0);
    EXPECT_FALSE(protocol::v12::ReadAssignment(wire, 4096, error));
    protocol::v12::WriteAssignment(bound, std::chrono::steady_clock::now() + std::chrono::seconds(1), &wire);
    wire.mutable_binding()->set_plugin_instance_id("无效实例");
    EXPECT_FALSE(protocol::v12::ReadAssignment(wire, 4096, error));
}

TEST(ExecutionCodecTest, ChildHeaderCarriesParentReferenceAndDerivedTransferLimits)
{
    const auto bound = Assignment();
    TaskStreamChildRequest child;
    child.operation = {bound.selection.release.pluginId, bound.selection.operation};
    child.caller = {bound.binding.taskId, bound.binding.pluginInstanceId, bound.binding.nodeInstanceId};
    child.request = {bound.requestId, 4096, 4096, 8192, std::chrono::steady_clock::now() + std::chrono::seconds(1)};
    workflow::v12::ChildTaskHeader wire;
    protocol::v12::WriteChildMetadata(child, child.caller.pluginInstanceId, child.caller.nodeInstanceId, &wire);
    const auto receivedAt = std::chrono::steady_clock::now();
    std::string error;
    const auto decoded = protocol::v12::ReadChildMetadata(wire, 4096, receivedAt, error);
    ASSERT_TRUE(decoded) << error;
    EXPECT_EQ(decoded->operation, child.operation);
    EXPECT_EQ(decoded->request.inputSize, child.request.inputSize);
    EXPECT_EQ(decoded->caller.taskId, child.caller.taskId);
    EXPECT_EQ(decoded->caller.pluginInstanceId, child.caller.pluginInstanceId);
    wire.set_caller_task_id("非法身份");
    EXPECT_FALSE(protocol::v12::ReadChildMetadata(wire, 4096, receivedAt, error));
}

TEST(ExecutionCodecTest, PublicationUsesSharedDefinitionAndRetiresSourceFields)
{
    const PluginDefinition definition{
        {"test.plugin", "1.0"}, "测试插件", {{"solve", PayloadEncoding::kJson, PayloadEncoding::kJson}}, {}
    };
    common::v12::PluginInstanceAdvertisement wire;
    protocol::v12::WriteInstanceAdvertisement(
        {Assignment().binding.pluginInstanceId,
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
    const auto decoded = protocol::v12::ReadInstanceAdvertisement(wire, error);
    ASSERT_TRUE(decoded) << error;
    if (!decoded) {
        return;
    }
    EXPECT_EQ(decoded->advertisement.definition, definition);
    wire.mutable_plugin()->mutable_definition()->add_operations()->CopyFrom(wire.plugin().definition().operations(0));
    const auto duplicate = protocol::v12::ReadInstanceAdvertisement(wire, error);
    ASSERT_TRUE(duplicate);
    EXPECT_TRUE(duplicate->advertisement.Validate());
}
TEST(ExecutionCodecTest, ChildWireEncodingRequiresExplicitInputLength)
{
    TaskStreamChildRequest child;
    workflow::v12::ChildTaskHeader wire;
    EXPECT_THROW(protocol::v12::WriteChildMetadata(child, {}, {}, &wire), std::invalid_argument);
    child.request.inputSize = 0;
    EXPECT_NO_THROW(protocol::v12::WriteChildMetadata(child, {}, {}, &wire));
    EXPECT_EQ(wire.input_size(), 0U);
}

TEST(ExecutionCodecTest, ExistingTaskCommandsContainOnlyReferences)
{
    const auto* fields = task::v12::TaskReference::descriptor();
    EXPECT_EQ(fields->field_count(), 3);
    EXPECT_NE(fields->FindFieldByName("task_id"), nullptr);
    EXPECT_NE(fields->FindFieldByName("plugin_instance_id"), nullptr);
    EXPECT_NE(fields->FindFieldByName("expected_node_instance_id"), nullptr);
    const auto* service = task::v12::PluginTaskService::descriptor();
    EXPECT_EQ(service->FindMethodByName("FetchTaskStream"), nullptr);
    EXPECT_EQ(service->FindMethodByName("ClaimExecution")->input_type(), fields);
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
    execution::v12::ExecutionState wire;
    protocol::v12::WriteExecutionState(state, &wire);
    auto decoded = protocol::v12::ReadExecutionState(wire);
    ASSERT_TRUE(decoded && decoded->progress);
    if (!decoded || !decoded->progress) {
        return;
    }
    EXPECT_EQ(decoded->progress->revision, 17U);
    wire.set_progress_stage("");
    EXPECT_FALSE(protocol::v12::ReadExecutionState(wire));
    wire.set_progress_stage(std::string(129, 'x'));
    EXPECT_FALSE(protocol::v12::ReadExecutionState(wire));
}
TEST(ExecutionCodecTest, QueryFailuresRejectInvalidErrorsWithoutInventingExecutionFacts)
{
    task::v12::QueryTaskDeliveryResponse response;
    execution_contract::ExecutionFailure failure;
    std::string message;
    EXPECT_FALSE(protocol::v12::ReadTaskDeliveryResponse(response, failure, message));
    EXPECT_EQ(failure.fact, execution_contract::ExecutionFact::kMayContinue);
    response.set_state(task::v12::AUTHORIZED);
    EXPECT_EQ(protocol::v12::ReadTaskDeliveryResponse(response, failure, message), task::v12::AUTHORIZED);
    response.set_state(static_cast<task::v12::TaskDeliveryState>(77));
    EXPECT_FALSE(protocol::v12::ReadTaskDeliveryResponse(response, failure, message));
    protocol::v12::WriteExecutionError(
        {execution_contract::ExecutionCode::kInstanceMismatch, {}, 17, execution_contract::ExecutionFact::kNotStarted},
        "旧接收实例", response.mutable_error()
    );
    EXPECT_FALSE(protocol::v12::ReadTaskDeliveryResponse(response, failure, message));
    EXPECT_EQ(failure.code, execution_contract::ExecutionCode::kInstanceMismatch);
    EXPECT_EQ(failure.fact, execution_contract::ExecutionFact::kMayContinue);
    EXPECT_EQ(message, "旧接收实例");
    const auto valid = response.error();
    for (const auto code :
         {execution::v12::ExecutionError::SUCCEEDED, execution::v12::ExecutionError::CODE_UNSPECIFIED,
          static_cast<execution::v12::ExecutionError::Code>(77)}) {
        *response.mutable_error() = valid;
        response.mutable_error()->set_code(code);
        EXPECT_FALSE(protocol::v12::ReadExecutionError(response.error(), failure, message));
    }
    *response.mutable_error() = valid;
    response.mutable_error()->set_message(std::string(protocol::v12::kMaxMessageBytes + 1, 'm'));
    EXPECT_FALSE(protocol::v12::ReadExecutionError(response.error(), failure, message));
    *response.mutable_error() = valid;
    response.mutable_error()->set_diagnostics(std::string(protocol::v12::kMaxDiagnosticBytes + 1, 'd'));
    EXPECT_FALSE(protocol::v12::ReadExecutionError(response.error(), failure, message));
}

TEST(ExecutionCodecTest, StateQueriesDistinguishUnknownErrorsAndMalformedResponses)
{
    const auto taskId = GenerateUuidV4();
    execution::v12::ExecutionStateResponse response;
    std::string error;
    EXPECT_FALSE(protocol::v12::ReadExecutionStateResponse(response, taskId, error));
    EXPECT_FALSE(error.empty());
    response.set_unknown(false);
    EXPECT_FALSE(protocol::v12::ReadExecutionStateResponse(response, taskId, error));
    EXPECT_FALSE(error.empty());
    response.set_unknown(true);
    EXPECT_FALSE(protocol::v12::ReadExecutionStateResponse(response, taskId, error));
    EXPECT_TRUE(error.empty());
    protocol::v12::WriteExecutionError(
        {execution_contract::ExecutionCode::kInstanceMismatch, {}, {}, execution_contract::ExecutionFact::kMayContinue},
        "实例已换代", response.mutable_error()
    );
    EXPECT_FALSE(protocol::v12::ReadExecutionStateResponse(response, taskId, error));
    EXPECT_NE(error.find("INSTANCE_MISMATCH"), std::string::npos);
    protocol::v12::WriteExecutionState(
        {taskId, execution_contract::ExecutionPhase::kDrained, {}, {}, {}}, response.mutable_state()
    );
    EXPECT_TRUE(protocol::v12::ReadExecutionStateResponse(response, taskId, error));
    EXPECT_TRUE(error.empty());
    response.mutable_state()->set_task_id(GenerateUuidV4());
    EXPECT_FALSE(protocol::v12::ReadExecutionStateResponse(response, taskId, error));
}
}  // namespace
TEST(ExecutionCodecTest, ErrorWriterRejectsUnknownCodeWithoutEnumRoundTrip)
{
    execution::v12::ExecutionError wire;
    execution_contract::ExecutionFailure invalid;
    invalid.code = static_cast<execution_contract::ExecutionCode>(999);
    EXPECT_THROW(protocol::v12::WriteExecutionError(invalid, "错误", &wire), std::invalid_argument);
    invalid.code = execution_contract::ExecutionCode::kSucceeded;
    EXPECT_THROW(protocol::v12::WriteExecutionError(invalid, "错误", &wire), std::invalid_argument);
}

}  // namespace dcp
