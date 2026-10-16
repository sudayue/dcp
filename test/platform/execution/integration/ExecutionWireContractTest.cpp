/** @brief RPC v10 的绑定、编码、交付摘要及业务失败合同；正文由正式任务流验证。 */
#include <limits>
#include <stdexcept>
#include <string>

#include <google/protobuf/io/coded_stream.h>
#include <google/protobuf/io/zero_copy_stream_impl_lite.h>
#include <gtest/gtest.h>

#include "contracts/PluginContract.h"
#include "node_control_v10.pb.h"
#include "node_execution_v10.pb.h"
#include "plugin_registration_service.pb.h"
#include "task_control_v10.pb.h"
#include "task_execution.pb.h"
#include "task_lifecycle.pb.h"
#include "transport/ExecutionCodec.h"
#include "workflow.pb.h"

namespace dcp::protocol::v10 {
namespace {
using execution_contract::ExecutionCode;
using execution_contract::ExecutionFact;
constexpr char kInstanceId[] = "00000000-0000-4000-8000-000000000001";

PluginDefinition Definition()
{
    PluginDefinition value;
    value.release = {"dcp.binary_echo", "1.0", std::string(64, 'a')};
    value.displayName = "二进制合同验证";
    value.operations = {{"test.echo", PayloadEncoding::kProtobuf, PayloadEncoding::kProtobuf}};
    return value;
}
execution_contract::ExecutionAuthorization Authorization()
{
    return {
        {Definition().release, "test.echo"},
        {kInstanceId, kInstanceId, kInstanceId, kInstanceId, kInstanceId},
        "request-1",
        1000,
        1024,
        4,
        kInstanceId,
        PayloadEncoding::kProtobuf
    };
}
TaskReport SuccessfulReport(std::size_t length = 4)
{
    return {
        TaskDelivered{PayloadEncoding::kProtobuf, length, {Definition().release, "test.echo", kInstanceId}},
        "结果已完整交付"
    };
}

TEST(ExecutionWireContractTest, DescriptorRoundTripValidatesFullOperationAndCapacity)
{
    const auto definition = Definition();
    common::v10::PluginInstanceAdvertisement encoded;
    WriteInstanceAdvertisement(
        {kInstanceId, "127.0.0.1:9200", "线合同测试", {definition, {{{definition.operations.front().name, 1, 1}}, 1}}},
        &encoded
    );
    std::string error;
    const auto decoded = ReadInstanceAdvertisement(encoded, error);
    if (!decoded) {
        FAIL() << error;
        return;
    }
    EXPECT_EQ(decoded->advertisement.definition.release, definition.release);
    EXPECT_EQ(decoded->advertisement.definition.displayName, definition.displayName);
    EXPECT_EQ(decoded->advertisement.definition.operations, definition.operations);
    EXPECT_EQ(decoded->advertisement.definition.limits, definition.limits);
    encoded.mutable_plugin()->mutable_definition()->mutable_operations(0)->set_input_encoding(
        execution::v10::PAYLOAD_ENCODING_UNSPECIFIED
    );
    EXPECT_FALSE(ReadInstanceAdvertisement(encoded, error));
    auto* operation = encoded.mutable_plugin()->mutable_definition()->mutable_operations(0);
    const auto* encodingField = operation->GetDescriptor()->FindFieldByName("input_encoding");
    ASSERT_NE(encodingField, nullptr);
    operation->GetReflection()->SetEnumValue(operation, encodingField, 100);
    EXPECT_FALSE(ReadInstanceAdvertisement(encoded, error));
}

TEST(ExecutionWireContractTest, BoundHeaderPreservesInputLengthEncodingDeadlineAndBudgetWithoutBody)
{
    const auto metadata = Authorization();
    task::v10::BoundTaskHeader encoded;
    WriteStreamAuthorization(metadata, kInstanceId, &encoded);
    task::v10::BoundTaskHeader parsed;
    ASSERT_TRUE(parsed.ParseFromString(encoded.SerializeAsString()));
    std::string error;
    const auto decoded = ReadStreamAuthorization(parsed, 4, error);
    if (!decoded) {
        FAIL() << error;
        return;
    }
    EXPECT_EQ(decoded->selection, metadata.selection);
    EXPECT_EQ(decoded->inputSize, 4U);
    EXPECT_EQ(decoded->inputEncoding, PayloadEncoding::kProtobuf);
    EXPECT_EQ(decoded->remainingTimeout, 1000U);
    EXPECT_EQ(decoded->maxResultSize, 1024U);
    EXPECT_EQ(decoded->binding.pluginInstanceId, kInstanceId);
    EXPECT_FALSE(ReadStreamAuthorization(parsed, 3, error));
    EXPECT_EQ(task::v10::CallHeader::descriptor()->FindFieldByName("input_payload"), nullptr);
    EXPECT_EQ(task::v10::CallHeader::descriptor()->FindFieldByName("input_schema"), nullptr);
}

TEST(ExecutionWireContractTest, InvalidCallIdentityEncodingAndBudgetsAreRejected)
{
    task::v10::BoundTaskHeader request;
    WriteStreamAuthorization(Authorization(), kInstanceId, &request);
    const auto valid = request;
    std::string error;

    request.clear_call();
    EXPECT_FALSE(ReadStreamAuthorization(request, 4, error));
    request = valid;
    request.mutable_binding()->set_node_instance_id("reused-invalid-instance");
    EXPECT_FALSE(ReadStreamAuthorization(request, 4, error));
    request = valid;
    request.mutable_binding()->clear_task_id();
    EXPECT_FALSE(ReadStreamAuthorization(request, 4, error));
    request = valid;
    request.mutable_call()->set_remaining_timeout(0);
    EXPECT_FALSE(ReadStreamAuthorization(request, 4, error));
    request = valid;
    request.mutable_call()->set_remaining_timeout(std::numeric_limits<std::uint64_t>::max());
    EXPECT_FALSE(ReadStreamAuthorization(request, 4, error));
    request = valid;
    request.mutable_call()->set_max_result_size(0);
    EXPECT_FALSE(ReadStreamAuthorization(request, 4, error));
    request = valid;
    request.mutable_call()->set_input_encoding(execution::v10::PAYLOAD_ENCODING_UNSPECIFIED);
    EXPECT_FALSE(ReadStreamAuthorization(request, 4, error));
    request = valid;
    request.mutable_call()->mutable_target()->set_plugin_id("model/7");
    EXPECT_FALSE(ReadStreamAuthorization(request, 4, error));
}

TEST(ExecutionWireContractTest, DeliveredSummaryPreservesLengthEncodingAndActualReceipt)
{
    const auto metadata = Authorization();
    task::v10::DeliveryOutcome response;
    WriteTaskReport(
        metadata.requestId, metadata.selection, PayloadEncoding::kProtobuf, kInstanceId, SuccessfulReport(), &response
    );
    EXPECT_TRUE(response.has_delivered());
    EXPECT_FALSE(response.has_error());
    const auto result =
        ReadTaskReport(response, metadata.requestId, metadata.selection, PayloadEncoding::kProtobuf, 1024);
    ASSERT_TRUE(result.IsSucceeded()) << result.message;
    const auto& delivered = std::get<TaskDelivered>(result.value);
    EXPECT_EQ(delivered.size, 4U);
    EXPECT_EQ(delivered.encoding, PayloadEncoding::kProtobuf);
    EXPECT_EQ(delivered.receipt.pluginInstanceId, kInstanceId);
    EXPECT_EQ(delivered.receipt.target, metadata.selection.release);
    EXPECT_EQ(task::v10::DeliveredResult::descriptor()->FindFieldByName("data"), nullptr);
}

TEST(ExecutionWireContractTest, FailurePreservesExternalCodeUncertaintyAndBinaryDiagnostics)
{
    const auto metadata = Authorization();
    const std::string diagnostics("\0\xff\x80", 3);
    const TaskReport failure{
        execution_contract::ExecutionFailure{ExecutionCode::kTimeout, diagnostics, 17, ExecutionFact::kMayContinue},
        "算法仍可能继续"
    };
    task::v10::DeliveryOutcome response;
    WriteTaskReport(
        metadata.requestId, metadata.selection, PayloadEncoding::kProtobuf, kInstanceId, failure, &response
    );
    EXPECT_FALSE(response.has_delivered());
    const auto result =
        ReadTaskReport(response, metadata.requestId, metadata.selection, PayloadEncoding::kProtobuf, 1024);
    EXPECT_EQ(result.Code(), ExecutionCode::kTimeout);
    EXPECT_EQ(std::get<execution_contract::ExecutionFailure>(result.value).externalCode, 17);
    EXPECT_EQ(std::get<execution_contract::ExecutionFailure>(result.value).diagnostics, diagnostics);
    EXPECT_TRUE(result.ExecutionMayContinue());
}

TEST(ExecutionWireContractTest, ChangedReleaseCorrelationMissingResultAndOversizedSummaryAreRejected)
{
    const auto metadata = Authorization();
    task::v10::DeliveryOutcome response;
    WriteTaskReport(
        metadata.requestId, metadata.selection, PayloadEncoding::kProtobuf, kInstanceId, SuccessfulReport(), &response
    );
    const auto valid = response;
    const auto read = [&](const task::v10::DeliveryOutcome& value, std::size_t budget = 1024) {
        return ReadTaskReport(value, metadata.requestId, metadata.selection, PayloadEncoding::kProtobuf, budget);
    };
    response.mutable_delivered()->mutable_target()->set_package_digest(std::string(64, 'b'));
    EXPECT_FALSE(read(response).IsSucceeded());
    response = valid;
    response.set_request_id("unrelated-request");
    EXPECT_FALSE(read(response).IsSucceeded());
    response = valid;
    response.clear_result();
    EXPECT_FALSE(read(response).IsSucceeded());
    response = valid;
    response.mutable_delivered()->set_encoding(execution::v10::PAYLOAD_ENCODING_UNSPECIFIED);
    EXPECT_FALSE(read(response).IsSucceeded());
    response = valid;
    response.mutable_delivered()->set_plugin_instance_id("old-instance");
    EXPECT_FALSE(read(response).IsSucceeded());
    EXPECT_FALSE(read(valid, 3).IsSucceeded());
}

TEST(ExecutionWireContractTest, WrongEncodingCannotBecomeReportedSuccessOrChangeBusinessValue)
{
    const auto metadata = Authorization();
    auto report = SuccessfulReport();
    std::get<TaskDelivered>(report.value).encoding = PayloadEncoding::kJson;
    task::v10::DeliveryOutcome response;
    EXPECT_THROW(
        WriteTaskReport(
            metadata.requestId, metadata.selection, PayloadEncoding::kProtobuf, kInstanceId, report, &response
        ),
        std::invalid_argument
    );
    EXPECT_TRUE(report.IsSucceeded());
    EXPECT_EQ(std::get<TaskDelivered>(report.value).encoding, PayloadEncoding::kJson);
    EXPECT_FALSE(response.has_delivered());
}

TEST(ExecutionWireContractTest, PluginUsesSubscriptionAndNodeHasOnlyPublication)
{
    const auto* pluginService = execution::v10::ExecutionControlService::descriptor();
    const auto* nodeService = node::v10::NodeExecutionService::descriptor();
    EXPECT_EQ(pluginService->FindMethodByName("Execute"), nullptr);
    EXPECT_EQ(pluginService->FindMethodByName("ExecuteStream"), nullptr);
    EXPECT_EQ(nodeService->FindMethodByName("Execute"), nullptr);
    ASSERT_NE(nodeService->FindMethodByName("PublishTask"), nullptr);
    const auto* subscriber = task::v10::PluginTaskService::descriptor();
    EXPECT_NE(subscriber->FindMethodByName("FetchTask"), nullptr);
    EXPECT_NE(subscriber->FindMethodByName("FetchTaskStream"), nullptr);
    EXPECT_NE(subscriber->FindMethodByName("ClaimExecution"), nullptr);
    EXPECT_EQ(subscriber->FindMethodByName("AuthorizeExecution"), nullptr);
    EXPECT_NE(subscriber->FindMethodByName("ReportTaskResult"), nullptr);
    EXPECT_NE(subscriber->FindMethodByName("QueryTaskDelivery"), nullptr);
    EXPECT_EQ(subscriber->FindMethodByName("InvokeChild"), nullptr);
}

TEST(ExecutionWireContractTest, MissingReceiptFailsEncodingWithoutChangingDeliveredSummary)
{
    const auto metadata = Authorization();
    TaskReport report{TaskDelivered{PayloadEncoding::kProtobuf, 6, {}}, "业务已返回"};
    task::v10::DeliveryOutcome response;
    EXPECT_THROW(
        WriteTaskReport(
            metadata.requestId, metadata.selection, PayloadEncoding::kProtobuf, kInstanceId, report, &response
        ),
        std::invalid_argument
    );
    EXPECT_TRUE(report.IsSucceeded());
    EXPECT_EQ(std::get<TaskDelivered>(report.value).size, 6U);
    EXPECT_FALSE(response.has_delivered());
}

TEST(ExecutionWireContractTest, RolesHaveSeparateServicesAndResponsesChooseExactlyOneBranch)
{
    const auto* confirmation = task::v10::TaskControlService::descriptor();
    EXPECT_NE(confirmation->FindMethodByName("ConfirmTaskBinding"), nullptr);
    EXPECT_EQ(confirmation->FindMethodByName("ClaimExecution"), nullptr);
    EXPECT_EQ(confirmation->FindMethodByName("InvokeChildStream"), nullptr);
    EXPECT_NE(workflow::v10::WorkflowService::descriptor()->FindMethodByName("InvokeChildStream"), nullptr);
    EXPECT_NE(execution::v10::ExecutionReportService::descriptor()->FindMethodByName("ReportExecutionState"), nullptr);
    EXPECT_EQ(execution::v10::ExecutionControlService::descriptor()->FindMethodByName("Probe"), nullptr);
    EXPECT_EQ(task::v10::BoundTaskHeader::descriptor()->FindFieldByName("protocol_version"), nullptr);
    EXPECT_EQ(task::v10::QueryTaskDeliveryResponse::descriptor()->FindFieldByName("execution_authorized"), nullptr);

    task::v10::BoundTaskResponse confirmationResponse;
    EXPECT_EQ(confirmationResponse.result_case(), task::v10::BoundTaskResponse::RESULT_NOT_SET);
    confirmationResponse.set_remaining_timeout(100);
    confirmationResponse.mutable_error()->set_code(execution::v10::ExecutionError::NOT_DISPATCHED);
    EXPECT_EQ(confirmationResponse.result_case(), task::v10::BoundTaskResponse::kError);
    EXPECT_EQ(confirmationResponse.remaining_timeout(), 0U);

    task::v10::FetchTaskResponse offer;
    offer.set_no_task(true);
    offer.mutable_task();
    EXPECT_EQ(offer.result_case(), task::v10::FetchTaskResponse::kTask);
    EXPECT_FALSE(offer.no_task());
}
TEST(ExecutionWireContractTest, RegistrationUsesInstanceAdvertisementAndRejectsLegacyWire)
{
    EXPECT_EQ(
        node::v10::PluginRegistrationService::descriptor()->FindMethodByName("RegisterPlugin")->input_type(),
        common::v10::PluginInstanceAdvertisement::descriptor()
    );
    const auto definition = Definition();
    const PluginAdvertisement advertisement{
        definition, {{{"test.echo", definition.limits.maxInputSize, definition.limits.maxResultSize}}, 1}
    };
    const PluginInstanceAdvertisement instance{kInstanceId, "127.0.0.1:9200", "登记实例", advertisement};
    common::v10::PluginInstanceAdvertisement request;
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
    common::v10::PluginInstanceAdvertisement oldRequest;
    if (oldRequest.ParseFromString(legacy)) {
        EXPECT_FALSE(ReadInstanceAdvertisement(oldRequest, error));
    }
}
}  // namespace
}  // namespace dcp::protocol::v10
