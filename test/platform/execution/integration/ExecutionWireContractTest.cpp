/** @brief RPC v13 的绑定、编码、交付说明及业务失败合同；正文由正式任务流验证。 */
#include <limits>
#include <stdexcept>
#include <string>
#include <variant>

#include <google/protobuf/io/coded_stream.h>
#include <google/protobuf/io/zero_copy_stream_impl_lite.h>
#include <gtest/gtest.h>

#include "contracts/PluginRegistration.h"
#include "node_control.pb.h"
#include "node_execution.pb.h"
#include "plugin_registration_service.pb.h"
#include "support/PluginRegistrationTestSupport.h"
#include "task_control.pb.h"
#include "task_execution.pb.h"
#include "task_lifecycle.pb.h"
#include "transport/ExecutionCodec.h"
#include "workflow.pb.h"

namespace dcp::protocol {
namespace {
using execution_contract::ExecutionCode;
using execution_contract::ExecutionFact;
constexpr char kInstanceId[] = "00000000-0000-4000-8000-000000000001";

PluginAdvertisement Definition()
{
    PluginAdvertisement value;
    value.publishedLimits = test::kTestPublishedLimits;
    value.contract.release = {"dcp.binary_echo", "1.0"};
    value.displayName = "二进制合同验证";
    value.contract.operations = {{"test.echo", PayloadEncoding::kProtobuf, PayloadEncoding::kProtobuf}};
    return value;
}
execution_contract::ExecutionAssignment Authorization()
{
    return {
        {Definition().contract.release, "test.echo"},
        {kInstanceId, kInstanceId, kInstanceId, kInstanceId, kInstanceId},
        "request-1",
        PayloadEncoding::kProtobuf
    };
}
TaskReport SuccessfulReport(std::size_t length = 4)
{
    return {
        TaskDelivered{PayloadEncoding::kProtobuf, length, {Definition().contract.release, "test.echo", kInstanceId}},
        "结果已完整交付"
    };
}

TEST(ExecutionWireContractTest, DescriptorRoundTripValidatesFullOperationAndCapacity)
{
    const auto definition = Definition();
    dcp::common::PluginInstanceAdvertisement encoded;
    WriteInstanceAdvertisement(
        {kInstanceId, "127.0.0.1:9200", "线合同测试",
         test::ConfigureSingleOperation(definition, definition.contract.operations.front().name, 1, 1)},
        &encoded
    );
    std::string error;
    const auto decoded = ReadInstanceAdvertisement(encoded, error);
    if (!decoded) {
        FAIL() << error;
        return;
    }
    EXPECT_EQ(decoded->advertisement.contract.release, definition.contract.release);
    EXPECT_EQ(decoded->advertisement.displayName, definition.displayName);
    EXPECT_EQ(decoded->advertisement.contract.operations, definition.contract.operations);
    EXPECT_EQ(decoded->advertisement.publishedLimits, definition.publishedLimits);
    encoded.mutable_plugin()->mutable_definition()->mutable_operations(0)->set_input_encoding(
        dcp::execution::PAYLOAD_ENCODING_UNSPECIFIED
    );
    EXPECT_FALSE(ReadInstanceAdvertisement(encoded, error));
    auto* operation = encoded.mutable_plugin()->mutable_definition()->mutable_operations(0);
    const auto* encodingField = operation->GetDescriptor()->FindFieldByName("input_encoding");
    ASSERT_NE(encodingField, nullptr);
    operation->GetReflection()->SetEnumValue(operation, encodingField, 100);
    EXPECT_FALSE(ReadInstanceAdvertisement(encoded, error));
}

TEST(ExecutionWireContractTest, AssignmentPreservesSelectionBindingAndDeadlineWithoutPayloadMetadata)
{
    const auto metadata = Authorization();
    dcp::task::TaskAssignment encoded;
    WriteAssignment(metadata, std::chrono::steady_clock::now() + std::chrono::seconds(1), &encoded);
    dcp::task::TaskAssignment parsed;
    ASSERT_TRUE(parsed.ParseFromString(encoded.SerializeAsString()));
    std::string error;
    const auto decoded = ReadAssignment(parsed, error);
    if (!decoded) {
        FAIL() << error;
        return;
    }
    EXPECT_EQ(decoded->selection, metadata.selection);
    EXPECT_GT(parsed.remaining_timeout(), 0U);
    EXPECT_LE(parsed.remaining_timeout(), 1000U);
    EXPECT_EQ(decoded->binding.pluginInstanceId, kInstanceId);
    EXPECT_EQ(dcp::task::TaskAssignment::descriptor()->FindFieldByName("input_size"), nullptr);
    EXPECT_EQ(dcp::task::TaskAssignment::descriptor()->FindFieldByName("max_result_size"), nullptr);
    EXPECT_EQ(dcp::task::TaskAssignment::descriptor()->FindFieldByName("input_payload"), nullptr);
    EXPECT_EQ(dcp::task::TaskAssignment::descriptor()->FindFieldByName("input_schema"), nullptr);
}

TEST(ExecutionWireContractTest, InvalidCallIdentityAndRemainingDeadlineAreRejected)
{
    dcp::task::TaskAssignment request;
    WriteAssignment(Authorization(), std::chrono::steady_clock::now() + std::chrono::seconds(1), &request);
    const auto valid = request;
    std::string error;

    request.clear_target();
    EXPECT_FALSE(ReadAssignment(request, error));
    request = valid;
    request.mutable_binding()->set_node_instance_id("reused-invalid-instance");
    EXPECT_FALSE(ReadAssignment(request, error));
    request = valid;
    request.mutable_binding()->clear_task_id();
    EXPECT_FALSE(ReadAssignment(request, error));
    request = valid;
    request.set_remaining_timeout(0);
    EXPECT_FALSE(ReadAssignment(request, error));
    request = valid;
    request.set_remaining_timeout(std::numeric_limits<std::uint64_t>::max());
    EXPECT_FALSE(ReadAssignment(request, error));
    request = valid;
    request.mutable_target()->set_plugin_id("model/7");
    const auto decoded = ReadAssignment(request, error);
    if (!decoded) {
        FAIL() << "合法执行目标解码失败：" << error;
    }
    EXPECT_EQ(decoded->selection.release.pluginId, "model/7");
    for (const auto& pluginId : {std::string{}, std::string(129, 'a')}) {
        request.mutable_target()->set_plugin_id(pluginId);
        EXPECT_FALSE(ReadAssignment(request, error));
    }
}

TEST(ExecutionWireContractTest, InputHeaderSeparatelyEncodesExplicitEmptyAndNonEmptyLengths)
{
    for (const std::uint64_t length : {0U, 4U}) {
        dcp::task::TaskStreamFrame encoded;
        encoded.mutable_input()->set_length(length);
        dcp::task::TaskStreamFrame parsed;
        ASSERT_TRUE(parsed.ParseFromString(encoded.SerializeAsString()));
        ASSERT_TRUE(parsed.has_input());
        EXPECT_EQ(parsed.input().length(), length);
    }
    EXPECT_EQ(dcp::task::PayloadHeader::descriptor()->FindFieldByName("max_result_size"), nullptr);
}

TEST(ExecutionWireContractTest, DeliveredSummaryPreservesLengthEncodingAndActualReceipt)
{
    const auto metadata = Authorization();
    dcp::task::DeliveryOutcome response;
    WriteTaskReport(metadata.requestId, SuccessfulReport(), &response);
    EXPECT_TRUE(response.has_delivered());
    EXPECT_FALSE(response.has_error());
    const auto decoded = ReadTaskReport(response, metadata.requestId, metadata.selection, PayloadEncoding::kProtobuf);
    ASSERT_TRUE(std::holds_alternative<TaskReport>(decoded));
    const auto& result = std::get<TaskReport>(decoded);
    ASSERT_TRUE(result.IsSucceeded()) << result.message;
    const auto& delivered = std::get<TaskDelivered>(result.value);
    EXPECT_EQ(delivered.size, 4U);
    EXPECT_EQ(delivered.encoding, PayloadEncoding::kProtobuf);
    EXPECT_EQ(delivered.receipt.pluginInstanceId, kInstanceId);
    EXPECT_EQ(delivered.receipt.target, metadata.selection.release);
    EXPECT_EQ(dcp::task::DeliveredResult::descriptor()->FindFieldByName("data"), nullptr);
}

TEST(ExecutionWireContractTest, FailurePreservesExternalCodeUncertaintyAndBinaryDiagnostics)
{
    const auto metadata = Authorization();
    const std::string diagnostics("\0\xff\x80", 3);
    const TaskReport failure{
        execution_contract::ExecutionFailure{ExecutionCode::kTimeout, diagnostics, 17, ExecutionFact::kMayContinue},
        "算法仍可能继续"
    };
    dcp::task::DeliveryOutcome response;
    WriteTaskReport(metadata.requestId, failure, &response);
    EXPECT_FALSE(response.has_delivered());
    const auto decoded = ReadTaskReport(response, metadata.requestId, metadata.selection, PayloadEncoding::kProtobuf);
    ASSERT_TRUE(std::holds_alternative<TaskReport>(decoded));
    const auto& result = std::get<TaskReport>(decoded);
    EXPECT_EQ(result.Code(), ExecutionCode::kTimeout);
    EXPECT_EQ(std::get<execution_contract::ExecutionFailure>(result.value).externalCode, 17);
    EXPECT_EQ(std::get<execution_contract::ExecutionFailure>(result.value).diagnostics, diagnostics);
    EXPECT_TRUE(result.ExecutionMayContinue());
}

TEST(ExecutionWireContractTest, ChangedReleaseCorrelationMissingResultEncodingAndInstanceAreRejected)
{
    const auto metadata = Authorization();
    dcp::task::DeliveryOutcome response;
    WriteTaskReport(metadata.requestId, SuccessfulReport(), &response);
    const auto valid = response;
    const auto read = [&](const dcp::task::DeliveryOutcome& value) {
        return ReadTaskReport(value, metadata.requestId, metadata.selection, PayloadEncoding::kProtobuf);
    };
    response.mutable_delivered()->mutable_target()->set_exact_version("2.0");
    EXPECT_TRUE(std::holds_alternative<std::string>(read(response)));
    response = valid;
    response.set_request_id("unrelated-request");
    EXPECT_TRUE(std::holds_alternative<std::string>(read(response)));
    response = valid;
    response.clear_result();
    EXPECT_TRUE(std::holds_alternative<std::string>(read(response)));
    response = valid;
    response.mutable_delivered()->set_encoding(dcp::execution::PAYLOAD_ENCODING_UNSPECIFIED);
    EXPECT_TRUE(std::holds_alternative<std::string>(read(response)));
    response = valid;
    response.mutable_delivered()->set_plugin_instance_id("old-instance");
    EXPECT_TRUE(std::holds_alternative<std::string>(read(response)));
}

TEST(ExecutionWireContractTest, ReportedEncodingMustMatchTheReadersFrozenContract)
{
    const auto metadata = Authorization();
    auto report = SuccessfulReport();
    std::get<TaskDelivered>(report.value).encoding = PayloadEncoding::kJson;
    dcp::task::DeliveryOutcome response;
    WriteTaskReport(metadata.requestId, report, &response);
    const auto result = ReadTaskReport(response, metadata.requestId, metadata.selection, PayloadEncoding::kProtobuf);
    EXPECT_TRUE(std::holds_alternative<std::string>(result));
    EXPECT_TRUE(report.IsSucceeded());
    EXPECT_EQ(std::get<TaskDelivered>(report.value).encoding, PayloadEncoding::kJson);
}

TEST(ExecutionWireContractTest, PluginAcceptsDirectTasksAndNodeOwnsAuthorization)
{
    const auto* pluginService = dcp::execution::ExecutionControlService::descriptor();
    const auto* nodeService = dcp::node::NodeExecutionService::descriptor();
    EXPECT_EQ(pluginService->FindMethodByName("Execute"), nullptr);
    EXPECT_EQ(pluginService->FindMethodByName("ExecuteStream"), nullptr);
    EXPECT_EQ(nodeService->FindMethodByName("Execute"), nullptr);
    ASSERT_NE(nodeService->FindMethodByName("PublishTask"), nullptr);
    const auto* subscriber = dcp::task::PluginTaskService::descriptor();
    EXPECT_EQ(subscriber->FindMethodByName("FetchTask"), nullptr);
    EXPECT_EQ(subscriber->FindMethodByName("QueryTaskOffer"), nullptr);
    EXPECT_EQ(subscriber->FindMethodByName("FetchTaskStream"), nullptr);
    EXPECT_NE(dcp::task::PluginExecutionService::descriptor()->FindMethodByName("ExecuteTask"), nullptr);
    EXPECT_NE(subscriber->FindMethodByName("ClaimExecution"), nullptr);
    EXPECT_EQ(subscriber->FindMethodByName("AuthorizeExecution"), nullptr);
    EXPECT_NE(subscriber->FindMethodByName("ReportTaskResult"), nullptr);
    EXPECT_NE(subscriber->FindMethodByName("QueryTaskDelivery"), nullptr);
    EXPECT_EQ(subscriber->FindMethodByName("AcquireExecutionActivity"), nullptr);
    EXPECT_EQ(subscriber->FindMethodByName("QueryExecutionActivity"), nullptr);
    EXPECT_EQ(subscriber->FindMethodByName("ReleaseExecutionActivity"), nullptr);
    EXPECT_EQ(subscriber->FindMethodByName("InvokeChild"), nullptr);
}

TEST(ExecutionWireContractTest, UnifiedOperationReservesTheRemovedClassificationField)
{
    const auto* operation = dcp::common::PluginOperation::descriptor();
    EXPECT_EQ(operation->FindFieldByName("kind"), nullptr);
    EXPECT_TRUE(operation->IsReservedNumber(4));
    EXPECT_TRUE(operation->IsReservedName("kind"));
}

TEST(ExecutionWireContractTest, MissingReceiptIsRejectedAtTheReceivingBoundary)
{
    const auto metadata = Authorization();
    TaskReport report{TaskDelivered{PayloadEncoding::kProtobuf, 6, {}}, "业务已返回"};
    dcp::task::DeliveryOutcome response;
    WriteTaskReport(metadata.requestId, report, &response);
    const auto received = ReadTaskReport(response, metadata.requestId, metadata.selection, PayloadEncoding::kProtobuf);
    EXPECT_TRUE(std::holds_alternative<std::string>(received));
    EXPECT_TRUE(report.IsSucceeded());
    EXPECT_EQ(std::get<TaskDelivered>(report.value).size, 6U);
    EXPECT_TRUE(response.has_delivered());
}

TEST(ExecutionWireContractTest, RolesHaveSeparateServicesAndResponsesChooseExactlyOneBranch)
{
    const auto* confirmation = dcp::task::TaskControlService::descriptor();
    EXPECT_NE(confirmation->FindMethodByName("ConfirmTaskBinding"), nullptr);
    EXPECT_EQ(confirmation->FindMethodByName("ClaimExecution"), nullptr);
    EXPECT_EQ(confirmation->FindMethodByName("InvokeChildStream"), nullptr);
    EXPECT_NE(dcp::workflow::WorkflowService::descriptor()->FindMethodByName("InvokeChildStream"), nullptr);
    EXPECT_NE(dcp::execution::ExecutionReportService::descriptor()->FindMethodByName("ReportExecutionState"), nullptr);
    EXPECT_EQ(dcp::execution::ExecutionControlService::descriptor()->FindMethodByName("Probe"), nullptr);
    EXPECT_EQ(dcp::task::TaskAssignment::descriptor()->FindFieldByName("protocol_version"), nullptr);
    EXPECT_EQ(dcp::task::QueryTaskDeliveryResponse::descriptor()->FindFieldByName("execution_authorized"), nullptr);

    dcp::task::BoundTaskResponse confirmationResponse;
    EXPECT_EQ(confirmationResponse.result_case(), dcp::task::BoundTaskResponse::RESULT_NOT_SET);
    confirmationResponse.set_remaining_timeout(100);
    confirmationResponse.mutable_error()->set_code(dcp::execution::ExecutionError::NOT_DISPATCHED);
    EXPECT_EQ(confirmationResponse.result_case(), dcp::task::BoundTaskResponse::kError);
    EXPECT_EQ(confirmationResponse.remaining_timeout(), 0U);
}
TEST(ExecutionWireContractTest, RegistrationHandshakeSeparatesVersionFromAdvertisementAndRejectsLegacyWire)
{
    EXPECT_EQ(
        dcp::node::PluginRegistrationService::descriptor()->FindMethodByName("RegisterPlugin")->input_type(),
        dcp::common::RegisterPluginRequest::descriptor()
    );
    const auto definition = Definition();
    const PluginAdvertisement advertisement = test::ConfigureSingleOperation(
        definition, "test.echo", definition.publishedLimits.maxInputBytes, definition.publishedLimits.maxResultBytes
    );
    const PluginInstanceAdvertisement instance{kInstanceId, "127.0.0.1:9200", "登记实例", advertisement};
    dcp::common::PluginInstanceAdvertisement request;
    WriteInstanceAdvertisement(instance, &request);
    std::string error;
    ASSERT_TRUE(ReadInstanceAdvertisement(request, error)) << error;
    const auto& oldPlugin = request.plugin();
    std::string legacy;
    {
        google::protobuf::io::StringOutputStream stream(&legacy);
        google::protobuf::io::CodedOutputStream output(&stream);
        const auto field = [&output](int number, const std::string& value) {
            output.WriteTag(static_cast<unsigned>(number * 8 + 2));
            output.WriteVarint32(static_cast<unsigned>(value.size()));
            output.WriteString(value);
        };
        // 旧请求字段：plugin=1、endpoint=2、instance_id=3、instance_name=4。
        field(1, oldPlugin.SerializeAsString());
        field(2, instance.rpcEndpoint);
        field(3, instance.instanceId);
        field(4, instance.instanceName);
    }
    dcp::common::PluginInstanceAdvertisement oldRequest;
    if (oldRequest.ParseFromString(legacy)) {
        EXPECT_FALSE(ReadInstanceAdvertisement(oldRequest, error));
    }
}
}  // namespace
}  // namespace dcp::protocol
