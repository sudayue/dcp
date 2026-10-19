#include <chrono>
#include <cstdint>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <type_traits>

#include <gtest/gtest.h>

#include "infra/identity/Uuid.h"
#include "task_execution.pb.h"
#include "transport/ExecutionCodec.h"
#include "transport/TaskExecution.h"

namespace dcp {
namespace {
TEST(TaskValueTest, DefaultOutcomeIsFailureWhileAnExplicitEmptyResultCanSucceed)
{
    const TaskOutcome initial;
    EXPECT_FALSE(initial.IsSucceeded());
    EXPECT_NE(initial.Code(), execution_contract::ExecutionCode::kSucceeded);
    const auto empty = TaskOutcome::Succeeded(
        PayloadEncoding::kJson, payload::Payload(std::string{}), {}, {{"test.plugin", "1.0"}, "solve", GenerateUuidV4()}
    );
    ASSERT_TRUE(empty.IsSucceeded());
    EXPECT_EQ(std::get<TaskSuccess>(empty.value).result.ByteSize(), 0U);
}

TEST(TaskValueTest, DeadlineConversionUsesOnlyTheRequestOriginAndCannotExtendOrOverflow)
{
    using namespace std::chrono_literals;
    const auto startedAt = std::chrono::steady_clock::time_point(10s);
    const auto original = startedAt + 1000ms + 500us;
    EXPECT_EQ(TightenTaskDeadline(original, startedAt, 1000), startedAt + 1000ms);
    EXPECT_EQ(TightenTaskDeadline(original, startedAt, 1001), original);
    EXPECT_EQ(TightenTaskDeadline(original, startedAt, std::numeric_limits<std::uint64_t>::max()), original);
    EXPECT_EQ(TightenTaskDeadline(original, startedAt, 0), startedAt);
    EXPECT_EQ(TightenTaskDeadline(startedAt - 1ms, startedAt, 1000), startedAt - 1ms);
}

TEST(ExecutionCodecTest, BinaryEncodingRoundTripsThroughThePublicV12Contract)
{
    EXPECT_EQ(protocol::v12::WritePayloadEncoding(PayloadEncoding::kBinary), execution::v12::BINARY);
    EXPECT_EQ(protocol::v12::ReadPayloadEncoding(execution::v12::BINARY), PayloadEncoding::kBinary);
}

TEST(ExecutionCodecTest, EnumWritersRejectUnknownValuesRatherThanInventingAValidDefault)
{
    for (const auto encoding : {PayloadEncoding::kJson, PayloadEncoding::kProtobuf, PayloadEncoding::kBinary}) {
        EXPECT_EQ(protocol::v12::ReadPayloadEncoding(protocol::v12::WritePayloadEncoding(encoding)), encoding);
    }
    EXPECT_THROW(protocol::v12::WritePayloadEncoding(PayloadEncoding::kUnspecified), std::invalid_argument);
    EXPECT_THROW(protocol::v12::WritePayloadEncoding(static_cast<PayloadEncoding>(77)), std::invalid_argument);
    execution::v12::ExecutionState state;
    EXPECT_THROW(
        protocol::v12::WriteExecutionState(
            {GenerateUuidV4(), static_cast<execution_contract::ExecutionPhase>(77), {}, {}, {}}, &state
        ),
        std::invalid_argument
    );
    PluginInstanceAdvertisement instance;
    instance.advertisement.definition.operations.push_back({"solve", PayloadEncoding::kJson, PayloadEncoding::kJson});
    common::v12::PluginInstanceAdvertisement wire;
    for (const auto kind : {PluginOperationKind::kCompute, PluginOperationKind::kWorkflow}) {
        instance.advertisement.definition.operations.front().kind = kind;
        EXPECT_NO_THROW(protocol::v12::WriteInstanceAdvertisement(instance, &wire));
    }
    instance.advertisement.definition.operations.front().kind = static_cast<PluginOperationKind>(77);
    EXPECT_THROW(protocol::v12::WriteInstanceAdvertisement(instance, &wire), std::invalid_argument);
}

TEST(ExecutionCodecTest, RegisteredOperationsHaveNoVisibilityField)
{
    const auto* operation = common::v12::PluginOperation::descriptor();
    EXPECT_EQ(operation->FindFieldByName("visibility"), nullptr);
    EXPECT_TRUE(operation->IsReservedNumber(5));
    EXPECT_TRUE(operation->IsReservedName("visibility"));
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
        "request-1"
    };
}
TEST(ExecutionCodecTest, DeliveryReportHasOnlyMetadataAndRejectsTargetMismatch)
{
    const auto bound = Assignment();
    const auto selection = dcp::PluginSelection{bound.selection.release, bound.selection.operation};
    const auto encoding = PayloadEncoding::kJson;
    const auto instance = GenerateUuidV4();
    const TaskReport report{
        TaskDelivered{encoding, 1024 * 1024 + 3, {selection.release, selection.operation, instance}}, "已交付"
    };
    task::v12::DeliveryOutcome wire;
    protocol::v12::WriteTaskReport(bound.requestId, report, &wire);
    const auto* fields = wire.delivered().GetDescriptor();
    EXPECT_EQ(fields->FindFieldByName("data"), nullptr);
    EXPECT_EQ(fields->FindFieldByName("output"), nullptr);
    EXPECT_EQ(fields->FindFieldByName("reference"), nullptr);
    auto decoded = protocol::v12::ReadTaskReport(wire, bound.requestId, selection, encoding);
    ASSERT_TRUE(decoded.IsSucceeded());
    EXPECT_EQ(std::get<TaskDelivered>(decoded.value).size, 1024 * 1024 + 3U);
    EXPECT_EQ(std::get<TaskDelivered>(decoded.value).receipt.pluginInstanceId, instance);
    const auto valid = wire;
    wire.set_request_id("different-request");
    EXPECT_FALSE(protocol::v12::ReadTaskReport(wire, bound.requestId, selection, encoding).IsSucceeded());
    wire = valid;
    wire.mutable_delivered()->set_plugin_instance_id("invalid-instance");
    EXPECT_FALSE(protocol::v12::ReadTaskReport(wire, bound.requestId, selection, encoding).IsSucceeded());
    wire = valid;
    wire.mutable_delivered()->set_encoding(execution::v12::BINARY);
    EXPECT_FALSE(protocol::v12::ReadTaskReport(wire, bound.requestId, selection, encoding).IsSucceeded());
    auto withoutExpected = protocol::v12::ReadTaskReport(wire, bound.requestId, selection, std::nullopt);
    ASSERT_TRUE(withoutExpected.IsSucceeded());
    EXPECT_EQ(std::get<TaskDelivered>(withoutExpected.value).encoding, PayloadEncoding::kBinary);
    auto* delivered = wire.mutable_delivered();
    delivered->GetReflection()->SetEnumValue(delivered, delivered->GetDescriptor()->FindFieldByName("encoding"), 999);
    EXPECT_FALSE(protocol::v12::ReadTaskReport(wire, bound.requestId, selection, std::nullopt).IsSucceeded());
    wire = valid;
    wire.mutable_delivered()->mutable_target()->set_operation("different");
    EXPECT_FALSE(protocol::v12::ReadTaskReport(wire, bound.requestId, selection, encoding).IsSucceeded());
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
    protocol::v12::WriteTaskReport("request", report, &wire);
    auto readStatus = protocol::v12::TaskReportReadStatus::kInvalid;
    auto decoded = protocol::v12::ReadTaskReport(wire, "request", {}, {}, &readStatus);
    EXPECT_EQ(readStatus, protocol::v12::TaskReportReadStatus::kValid);
    EXPECT_EQ(decoded.Code(), execution_contract::ExecutionCode::kUnavailable);
    EXPECT_TRUE(decoded.WasNotStarted());
    EXPECT_EQ(std::get<execution_contract::ExecutionFailure>(decoded.value).externalCode, 17);
    EXPECT_EQ(std::get<execution_contract::ExecutionFailure>(decoded.value).diagnostics, "独立诊断");
    wire.mutable_error()->GetReflection()->SetEnumValue(
        wire.mutable_error(), wire.error().GetDescriptor()->FindFieldByName("fact"), 77
    );
    auto invalid = protocol::v12::ReadTaskReport(wire, "request", {}, {}, &readStatus);
    EXPECT_EQ(readStatus, protocol::v12::TaskReportReadStatus::kInvalid);
    EXPECT_EQ(invalid.Code(), execution_contract::ExecutionCode::kInstanceMismatch);
    EXPECT_TRUE(invalid.ExecutionMayContinue());
}

TEST(ExecutionCodecTest, AssignmentCarriesOnlyFrozenTaskFactsAndRejectsInvalidBoundaries)
{
    auto bound = Assignment();
    task::v12::TaskAssignment wire;
    protocol::v12::WriteAssignment(bound, std::chrono::steady_clock::now() + std::chrono::seconds(1), &wire);
    std::string error;
    const auto decoded = protocol::v12::ReadAssignment(wire, error);
    ASSERT_TRUE(decoded) << error;
    EXPECT_EQ(decoded->selection, bound.selection);
    EXPECT_EQ(decoded->binding.taskId, bound.binding.taskId);
    const std::string opaqueRequestId("请求\0编号", 13);
    wire.set_request_id(opaqueRequestId);
    const auto opaque = protocol::v12::ReadAssignment(wire, error);
    ASSERT_TRUE(opaque) << error;
    EXPECT_EQ(opaque->requestId, opaqueRequestId);
    for (const auto& requestId : {std::string{}, std::string(129, 'a')}) {
        wire.set_request_id(requestId);
        EXPECT_FALSE(protocol::v12::ReadAssignment(wire, error));
    }
    wire.set_request_id(bound.requestId);
    for (const auto* field :
         {"input_encoding", "input_size", "max_result_size", "call", "input_schema", "protocol_version",
          "input_payload", "data_reference"}) {
        EXPECT_EQ(wire.GetDescriptor()->FindFieldByName(field), nullptr);
    }
    wire.set_remaining_timeout(0);
    EXPECT_FALSE(protocol::v12::ReadAssignment(wire, error));
    protocol::v12::WriteAssignment(bound, std::chrono::steady_clock::now() + std::chrono::seconds(1), &wire);
    wire.mutable_binding()->set_plugin_instance_id("无效实例");
    EXPECT_FALSE(protocol::v12::ReadAssignment(wire, error));
}

TEST(ExecutionCodecTest, ChildHeaderCarriesOnlyTargetParentReferenceAndDeadline)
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
    const auto decoded = protocol::v12::ReadChildMetadata(wire, receivedAt, error);
    ASSERT_TRUE(decoded) << error;
    EXPECT_EQ(decoded->operation, child.operation);
    EXPECT_FALSE(decoded->request.inputSize);
    EXPECT_EQ(decoded->request.maxResultSize, 0U);
    EXPECT_EQ(wire.GetDescriptor()->FindFieldByName("input_size"), nullptr);
    EXPECT_EQ(wire.GetDescriptor()->FindFieldByName("max_result_size"), nullptr);
    EXPECT_EQ(decoded->caller.taskId, child.caller.taskId);
    EXPECT_EQ(decoded->caller.pluginInstanceId, child.caller.pluginInstanceId);
    const std::string opaqueRequestId("child\0request", 13);
    wire.set_request_id(opaqueRequestId);
    const auto opaque = protocol::v12::ReadChildMetadata(wire, receivedAt, error);
    ASSERT_TRUE(opaque) << error;
    EXPECT_EQ(opaque->request.requestId, opaqueRequestId);
    for (const auto& requestId : {std::string{}, std::string(129, 'a')}) {
        wire.set_request_id(requestId);
        EXPECT_FALSE(protocol::v12::ReadChildMetadata(wire, receivedAt, error));
    }
    wire.set_request_id(child.request.requestId);
    wire.set_caller_task_id("非法身份");
    EXPECT_FALSE(protocol::v12::ReadChildMetadata(wire, receivedAt, error));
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
TEST(ExecutionCodecTest, ChildWireDoesNotEncodeLocalLengthCacheOrInstanceResultLimit)
{
    TaskStreamChildRequest child;
    workflow::v12::ChildTaskHeader wire;
    EXPECT_NO_THROW(protocol::v12::WriteChildMetadata(child, {}, {}, &wire));
    const auto first = wire.SerializeAsString();
    child.request.inputSize = 1234;
    child.request.maxResultSize = 5678;
    protocol::v12::WriteChildMetadata(child, {}, {}, &wire);
    EXPECT_EQ(wire.SerializeAsString(), first);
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
    wire.set_progress_stage("Calculating");
    wire.set_progress_completed(4);
    wire.set_progress_total(3);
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
