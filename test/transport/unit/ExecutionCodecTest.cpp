#include <chrono>
#include <cstdint>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include <gtest/gtest.h>

#include "contracts/PluginVersion.h"
#include "infra/identity/Uuid.h"
#include "support/PluginRegistrationTestSupport.h"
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

TEST(TaskValueTest, SelectedOperationWriterReplacesCompleteWireContractAndRoundTripsItsFrozenFields)
{
    using namespace std::chrono_literals;
    const auto started = std::chrono::steady_clock::time_point(10s);
    TaskStreamContract contract;
    contract.selection = {{"test.plugin", "1.2.3"}, "solve"};
    contract.pluginInstanceId = GenerateUuidV4();
    contract.inputEncoding = PayloadEncoding::kJson;
    contract.outputEncoding = PayloadEncoding::kBinary;
    contract.request = {"child-request", 0, 1024, 8192, started + 1s};
    workflow::v13::SelectedOperation selected;
    selected.GetReflection()->MutableUnknownFields(&selected)->AddVarint(1000, 42);
    protocol::v13::WriteSelectedOperation(contract, 500, &selected);
    EXPECT_EQ(selected.target().plugin_id(), "test.plugin");
    EXPECT_EQ(selected.target().exact_version(), "1.2.3");
    EXPECT_EQ(selected.target().operation(), "solve");
    EXPECT_EQ(selected.input_encoding(), execution::v13::JSON);
    EXPECT_EQ(selected.output_encoding(), execution::v13::BINARY);
    EXPECT_EQ(selected.plugin_instance_id(), contract.pluginInstanceId);
    EXPECT_EQ(selected.max_result_size(), 8192U);
    EXPECT_EQ(selected.remaining_timeout(), 500U);
    EXPECT_EQ(selected.GetReflection()->GetUnknownFields(selected).field_count(), 0);
    TaskStreamChildRequest child;
    child.request = contract.request;
    child.operation = {"test.plugin", "solve"};
    const auto decoded = protocol::v13::ReadSelectedOperation(selected, child, started, started + 100ms, 1000);
    ASSERT_TRUE(std::holds_alternative<TaskStreamContract>(decoded));
    auto expected = contract;
    expected.request.deadline = started + 500ms;
    EXPECT_EQ(std::get<TaskStreamContract>(decoded), expected);
}

TEST(TaskValueTest, SelectedOperationKeepsChildLimitsAndOnlyTightensDeadline)
{
    using namespace std::chrono_literals;
    const auto started = std::chrono::steady_clock::time_point(10s);
    TaskStreamChildRequest child;
    child.request = {"child-request", 0, 1024, 1, started + 1s};
    child.operation = {"test.plugin", "solve"};
    workflow::v13::SelectedOperation selected;
    selected.mutable_target()->set_plugin_id("test.plugin");
    selected.mutable_target()->set_exact_version("1.0");
    selected.mutable_target()->set_operation("solve");
    selected.set_plugin_instance_id(GenerateUuidV4());
    selected.set_input_encoding(execution::v13::JSON);
    selected.set_output_encoding(execution::v13::BINARY);
    selected.set_max_result_size(4096);
    selected.set_remaining_timeout(500);
    auto decoded = protocol::v13::ReadSelectedOperation(selected, child, started, started + 100ms, 1000);
    ASSERT_TRUE(std::holds_alternative<TaskStreamContract>(decoded));
    const auto& contract = std::get<TaskStreamContract>(decoded);
    EXPECT_EQ(contract.request.maxResultSize, 4096U);
    EXPECT_EQ(contract.request.inputSize, 0U);
    EXPECT_EQ(contract.request.deadline, started + 500ms);
    EXPECT_EQ(contract.selection, (PluginSelection{{"test.plugin", "1.0"}, "solve"}));
    EXPECT_EQ(contract.pluginInstanceId, selected.plugin_instance_id());

    const auto invalid = [&](workflow::v13::SelectedOperation candidate) {
        const auto result = protocol::v13::ReadSelectedOperation(candidate, child, started, started + 100ms, 1000);
        ASSERT_TRUE(std::holds_alternative<TaskReport>(result));
        EXPECT_EQ(std::get<TaskReport>(result).Code(), execution_contract::ExecutionCode::kTransportFailure);
        EXPECT_TRUE(std::get<TaskReport>(result).ExecutionMayContinue());
    };
    auto changed = selected;
    changed.mutable_target()->set_plugin_id("other.plugin");
    invalid(changed);
    changed = selected;
    changed.mutable_target()->set_operation("other");
    invalid(changed);
    changed = selected;
    changed.mutable_target()->set_exact_version("");
    invalid(changed);
    changed = selected;
    changed.set_plugin_instance_id("bad-instance");
    invalid(changed);
    changed = selected;
    changed.set_input_encoding(static_cast<execution::v13::PayloadEncoding>(0));
    invalid(changed);
    changed = selected;
    changed.set_max_result_size(0);
    invalid(changed);
    changed = selected;
    changed.set_remaining_timeout(0);
    invalid(changed);
    changed = selected;
    changed.set_remaining_timeout(1001);
    invalid(changed);
    const auto late = protocol::v13::ReadSelectedOperation(selected, child, started, started + 500ms, 1000);
    ASSERT_TRUE(std::holds_alternative<TaskReport>(late));
    EXPECT_EQ(std::get<TaskReport>(late).Code(), execution_contract::ExecutionCode::kTimeout);
    EXPECT_TRUE(std::get<TaskReport>(late).ExecutionMayContinue());
}

TEST(TaskValueTest, CompleteStreamEqualityIncludesMissingLengthDeadlineAndFrozenSelection)
{
    TaskStreamContract original;
    original.request.requestId = "request";
    original.request.inputSize = 0;
    original.request.maxInputSize = 1024;
    original.request.maxResultSize = 2048;
    original.request.deadline = std::chrono::steady_clock::now();
    original.selection = {{"test.plugin", "1.0"}, "solve"};
    original.inputEncoding = PayloadEncoding::kJson;
    original.outputEncoding = PayloadEncoding::kBinary;
    original.pluginInstanceId = GenerateUuidV4();
    EXPECT_EQ(original, original);
    EXPECT_FALSE(original != original);
    std::vector<TaskStreamContract> different(11, original);
    different[0].request.requestId = "other";
    different[1].request.inputSize.reset();
    different[2].request.inputSize = 1;
    different[3].request.maxInputSize = 1025;
    different[4].request.maxResultSize = 2049;
    different[5].request.deadline += std::chrono::nanoseconds(1);
    different[6].selection.release.pluginId = "other.plugin";
    different[7].selection.release.version = "1.0.0";
    different[8].selection.operation = "other";
    different[9].inputEncoding = PayloadEncoding::kBinary;
    different[10].outputEncoding = PayloadEncoding::kJson;
    for (const auto& changed : different) {
        EXPECT_NE(original, changed);
        EXPECT_NE(changed, original);
    }
    auto otherInstance = original;
    otherInstance.pluginInstanceId = GenerateUuidV4();
    EXPECT_NE(original, otherInstance);
}

TEST(ExecutionCodecTest, BinaryEncodingRoundTripsThroughThePublicV13Contract)
{
    EXPECT_EQ(protocol::v13::WritePayloadEncoding(PayloadEncoding::kBinary), execution::v13::BINARY);
    EXPECT_EQ(protocol::v13::ReadPayloadEncoding(execution::v13::BINARY), PayloadEncoding::kBinary);
}

TEST(ExecutionCodecTest, EnumWritersRejectUnknownValuesRatherThanInventingAValidDefault)
{
    for (const auto encoding : {PayloadEncoding::kJson, PayloadEncoding::kProtobuf, PayloadEncoding::kBinary}) {
        EXPECT_EQ(protocol::v13::ReadPayloadEncoding(protocol::v13::WritePayloadEncoding(encoding)), encoding);
    }
    EXPECT_THROW(protocol::v13::WritePayloadEncoding(PayloadEncoding::kUnspecified), std::invalid_argument);
    // 故意构造未知编码，验证写入边界拒绝非法枚举。
    // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange)
    const auto unknownEncoding = static_cast<PayloadEncoding>(77);
    EXPECT_THROW(protocol::v13::WritePayloadEncoding(unknownEncoding), std::invalid_argument);
    execution::v13::ExecutionState state;
    // 故意构造未知阶段，验证写入边界拒绝非法枚举。
    // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange)
    const auto unknownPhase = static_cast<execution_contract::ExecutionPhase>(77);
    EXPECT_THROW(
        protocol::v13::WriteExecutionState({GenerateUuidV4(), unknownPhase, {}, {}, {}}, &state), std::invalid_argument
    );
}

TEST(ExecutionCodecTest, RegisteredOperationsHaveNoVisibilityField)
{
    const auto* operation = common::v13::PluginOperation::descriptor();
    EXPECT_EQ(operation->FindFieldByName("visibility"), nullptr);
    EXPECT_TRUE(operation->IsReservedNumber(5));
    EXPECT_TRUE(operation->IsReservedName("visibility"));
    EXPECT_EQ(operation->FindFieldByName("kind"), nullptr);
    EXPECT_TRUE(operation->IsReservedNumber(4));
    EXPECT_TRUE(operation->IsReservedName("kind"));
}

TEST(ExecutionCodecTest, PublicV13RetiresReleaseAndBodyDigestFields)
{
    const auto* target = execution::v13::ExecutionTarget::descriptor();
    EXPECT_EQ(target->FindFieldByName("package_digest"), nullptr);
    EXPECT_TRUE(target->IsReservedNumber(3));
    const auto* publication = common::v13::PluginPublication::descriptor();
    EXPECT_EQ(publication->FindFieldByName("package_digest"), nullptr);
    EXPECT_TRUE(publication->IsReservedNumber(6));
    const auto* body = task::v13::PayloadHeader::descriptor();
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

common::v13::PluginInstanceAdvertisement InstanceAdvertisement()
{
    const auto definition = test::MakePublication(
        {"test.plugin", "1.0"}, "测试插件", {{"solve", PayloadEncoding::kJson, PayloadEncoding::kJson}}
    );
    common::v13::PluginInstanceAdvertisement wire;
    protocol::v13::WriteInstanceAdvertisement(
        {GenerateUuidV4(), "127.0.0.1:9200", "编解码测试", test::ConfigureSingleOperation(definition, "solve", 1, 1)},
        &wire
    );
    return wire;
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
    task::v13::DeliveryOutcome wire;
    protocol::v13::WriteTaskReport(bound.requestId, report, &wire);
    const auto* fields = wire.delivered().GetDescriptor();
    EXPECT_EQ(fields->FindFieldByName("data"), nullptr);
    EXPECT_EQ(fields->FindFieldByName("output"), nullptr);
    EXPECT_EQ(fields->FindFieldByName("reference"), nullptr);
    auto decodedResult = protocol::v13::ReadTaskReport(wire, bound.requestId, selection, encoding);
    ASSERT_TRUE(std::holds_alternative<TaskReport>(decodedResult));
    const auto& decoded = std::get<TaskReport>(decodedResult);
    ASSERT_TRUE(decoded.IsSucceeded());
    EXPECT_EQ(std::get<TaskDelivered>(decoded.value).size, 1024 * 1024 + 3U);
    EXPECT_EQ(std::get<TaskDelivered>(decoded.value).receipt.pluginInstanceId, instance);
    const auto valid = wire;
    wire.set_request_id("different-request");
    EXPECT_TRUE(
        std::holds_alternative<std::string>(protocol::v13::ReadTaskReport(wire, bound.requestId, selection, encoding))
    );
    wire = valid;
    wire.mutable_delivered()->set_plugin_instance_id("invalid-instance");
    EXPECT_TRUE(
        std::holds_alternative<std::string>(protocol::v13::ReadTaskReport(wire, bound.requestId, selection, encoding))
    );
    wire = valid;
    wire.mutable_delivered()->set_encoding(execution::v13::BINARY);
    EXPECT_TRUE(
        std::holds_alternative<std::string>(protocol::v13::ReadTaskReport(wire, bound.requestId, selection, encoding))
    );
    auto withoutExpectedResult = protocol::v13::ReadTaskReport(wire, bound.requestId, selection, std::nullopt);
    ASSERT_TRUE(std::holds_alternative<TaskReport>(withoutExpectedResult));
    const auto& withoutExpected = std::get<TaskReport>(withoutExpectedResult);
    ASSERT_TRUE(withoutExpected.IsSucceeded());
    EXPECT_EQ(std::get<TaskDelivered>(withoutExpected.value).encoding, PayloadEncoding::kBinary);
    auto* delivered = wire.mutable_delivered();
    delivered->GetReflection()->SetEnumValue(delivered, delivered->GetDescriptor()->FindFieldByName("encoding"), 999);
    EXPECT_TRUE(std::holds_alternative<std::string>(
        protocol::v13::ReadTaskReport(wire, bound.requestId, selection, std::nullopt)
    ));
    wire = valid;
    wire.mutable_delivered()->mutable_target()->set_operation("different");
    EXPECT_TRUE(
        std::holds_alternative<std::string>(protocol::v13::ReadTaskReport(wire, bound.requestId, selection, encoding))
    );
}

TEST(ExecutionCodecTest, DeliveryProtocolHasNoSecondBodyOrLegacyExecutionMethods)
{
    const auto* report = task::v13::DeliveryOutcome::descriptor();
    EXPECT_EQ(report->FindFieldByName("data"), nullptr);
    EXPECT_EQ(report->FindFieldByName("input"), nullptr);
    EXPECT_EQ(report->FindFieldByName("protocol_version"), nullptr);
    EXPECT_EQ(task::v13::TaskStreamFrame::descriptor()->FindFieldByName("request_id"), nullptr);
    EXPECT_EQ(task::v13::PayloadHeader::descriptor()->FindFieldByName("encoding"), nullptr);
    EXPECT_EQ(task::v13::PluginTaskService::descriptor()->FindMethodByName("InvokeChild"), nullptr);
    EXPECT_EQ(task::v13::PluginTaskService::descriptor()->FindMethodByName("FetchTask"), nullptr);
    EXPECT_NE(task::v13::PluginExecutionService::descriptor()->FindMethodByName("ExecuteTask"), nullptr);
}

TEST(ExecutionCodecTest, DeliveryFailurePreservesFactsAndRejectsUnknownFact)
{
    task::v13::DeliveryOutcome wire;
    const TaskReport report{
        execution_contract::ExecutionFailure{
            execution_contract::ExecutionCode::kUnavailable, "独立诊断", 17,
            execution_contract::ExecutionFact::kNotStarted
        },
        "接纳前拒绝"
    };
    protocol::v13::WriteTaskReport("request", report, &wire);
    auto decodedResult = protocol::v13::ReadTaskReport(wire, "request", {}, {});
    ASSERT_TRUE(std::holds_alternative<TaskReport>(decodedResult));
    const auto& decoded = std::get<TaskReport>(decodedResult);
    EXPECT_EQ(decoded.Code(), execution_contract::ExecutionCode::kUnavailable);
    EXPECT_TRUE(decoded.WasNotStarted());
    EXPECT_EQ(std::get<execution_contract::ExecutionFailure>(decoded.value).externalCode, 17);
    EXPECT_EQ(std::get<execution_contract::ExecutionFailure>(decoded.value).diagnostics, "独立诊断");
    wire.mutable_error()->GetReflection()->SetEnumValue(
        wire.mutable_error(), wire.error().GetDescriptor()->FindFieldByName("fact"), 77
    );
    const auto invalid = protocol::v13::ReadTaskReport(wire, "request", {}, {});
    ASSERT_TRUE(std::holds_alternative<std::string>(invalid));
    EXPECT_FALSE(std::get<std::string>(invalid).empty());
}

TEST(ExecutionCodecTest, AssignmentCarriesOnlyFrozenTaskFactsAndRejectsInvalidBoundaries)
{
    auto bound = Assignment();
    task::v13::TaskAssignment wire;
    protocol::v13::WriteAssignment(bound, std::chrono::steady_clock::now() + std::chrono::seconds(1), &wire);
    std::string error;
    const auto decoded = protocol::v13::ReadAssignment(wire, error);
    if (!decoded) {
        FAIL() << error;
        return;
    }
    EXPECT_EQ(decoded->selection, bound.selection);
    EXPECT_EQ(decoded->binding.taskId, bound.binding.taskId);
    const std::string opaqueRequestId("请求\0编号", 13);
    wire.set_request_id(opaqueRequestId);
    const auto opaque = protocol::v13::ReadAssignment(wire, error);
    if (!opaque) {
        FAIL() << error;
        return;
    }
    EXPECT_EQ(opaque->requestId, opaqueRequestId);
    for (const auto& requestId : {std::string{}, std::string(129, 'a')}) {
        wire.set_request_id(requestId);
        EXPECT_FALSE(protocol::v13::ReadAssignment(wire, error));
    }
    wire.set_request_id(bound.requestId);
    for (const auto* field :
         {"input_encoding", "input_size", "max_result_size", "call", "input_schema", "protocol_version",
          "input_payload", "data_reference"}) {
        EXPECT_EQ(wire.GetDescriptor()->FindFieldByName(field), nullptr);
    }
    wire.set_remaining_timeout(0);
    EXPECT_FALSE(protocol::v13::ReadAssignment(wire, error));
    protocol::v13::WriteAssignment(bound, std::chrono::steady_clock::now() + std::chrono::seconds(1), &wire);
    wire.mutable_binding()->set_plugin_instance_id("无效实例");
    EXPECT_FALSE(protocol::v13::ReadAssignment(wire, error));
}

TEST(ExecutionCodecTest, ChildHeaderCarriesOnlyTargetParentReferenceAndDeadline)
{
    const auto bound = Assignment();
    TaskStreamChildRequest child;
    child.operation = {bound.selection.release.pluginId, bound.selection.operation};
    child.caller = {bound.binding.taskId, bound.binding.pluginInstanceId, bound.binding.nodeInstanceId};
    child.request = {bound.requestId, 4096, 4096, 8192, std::chrono::steady_clock::now() + std::chrono::seconds(1)};
    workflow::v13::ChildTaskHeader wire;
    protocol::v13::WriteChildMetadata(child, child.caller.pluginInstanceId, child.caller.nodeInstanceId, &wire);
    const auto receivedAt = std::chrono::steady_clock::now();
    std::string error;
    const auto decoded = protocol::v13::ReadChildMetadata(wire, receivedAt, error);
    if (!decoded) {
        FAIL() << error;
        return;
    }
    EXPECT_EQ(decoded->operation, child.operation);
    EXPECT_FALSE(decoded->request.inputSize);
    EXPECT_EQ(decoded->request.maxResultSize, 0U);
    EXPECT_EQ(wire.GetDescriptor()->FindFieldByName("input_size"), nullptr);
    EXPECT_EQ(wire.GetDescriptor()->FindFieldByName("max_result_size"), nullptr);
    EXPECT_EQ(decoded->caller.taskId, child.caller.taskId);
    EXPECT_EQ(decoded->caller.pluginInstanceId, child.caller.pluginInstanceId);
    const std::string opaqueRequestId("child\0request", 13);
    wire.set_request_id(opaqueRequestId);
    const auto opaque = protocol::v13::ReadChildMetadata(wire, receivedAt, error);
    if (!opaque) {
        FAIL() << error;
        return;
    }
    EXPECT_EQ(opaque->request.requestId, opaqueRequestId);
    for (const auto& requestId : {std::string{}, std::string(129, 'a')}) {
        wire.set_request_id(requestId);
        EXPECT_FALSE(protocol::v13::ReadChildMetadata(wire, receivedAt, error));
    }
    wire.set_request_id(child.request.requestId);
    wire.set_caller_task_id("非法身份");
    EXPECT_FALSE(protocol::v13::ReadChildMetadata(wire, receivedAt, error));
}

TEST(ExecutionCodecTest, PublicationUsesSharedDefinitionAndRetiresSourceFields)
{
    const auto definition = test::MakePublication(
        {"test.plugin", "1.0"}, "测试插件", {{"solve", PayloadEncoding::kJson, PayloadEncoding::kJson}}
    );
    common::v13::PluginInstanceAdvertisement wire;
    protocol::v13::WriteInstanceAdvertisement(
        {Assignment().binding.pluginInstanceId, "127.0.0.1:9200", "编解码测试",
         test::ConfigureSingleOperation(definition, definition.contract.operations.front().name, 1, 1)},
        &wire
    );
    const auto* descriptor = wire.plugin().definition().GetDescriptor();
    EXPECT_EQ(descriptor->FindFieldByName("source"), nullptr);
    EXPECT_EQ(descriptor->FindFieldByName("adapter"), nullptr);
    EXPECT_EQ(descriptor->FindFieldByNumber(3), nullptr);
    EXPECT_EQ(descriptor->FindFieldByNumber(4), nullptr);
    std::string error;
    const auto decoded = protocol::v13::ReadInstanceAdvertisement(wire, error);
    if (!decoded) {
        FAIL() << error;
        return;
    }
    EXPECT_EQ(decoded->advertisement, test::ConfigureSingleOperation(definition, "solve", 1, 1));
    wire.mutable_plugin()->mutable_definition()->add_operations()->CopyFrom(wire.plugin().definition().operations(0));
    const auto duplicate = protocol::v13::ReadInstanceAdvertisement(wire, error);
    if (!duplicate) {
        FAIL() << error;
        return;
    }
    EXPECT_TRUE(duplicate->advertisement.Validate());
}

TEST(ExecutionCodecTest, RegistrationSeparatesPublishedProfileFromActualEnabledConfiguration)
{
    auto advertisement = test::MakePublication(
        {"test.mixed", "1.0"}, "",
        {{"calculate", PayloadEncoding::kProtobuf, PayloadEncoding::kBinary},
         {"orchestrate", PayloadEncoding::kJson, PayloadEncoding::kJson}},
        {8, 64, 1024 * 1024, 4096, 8192}
    );
    advertisement = test::ConfigureSingleOperation(std::move(advertisement), "orchestrate", 16, 32, 7);
    advertisement.maxActiveExecutions = 2;
    ASSERT_FALSE(advertisement.Validate());
    const PluginInstanceAdvertisement original{GenerateUuidV4(), "127.0.0.1:9200", "实际能力测试", advertisement, 123,
                                               987654321ULL};
    common::v13::PluginInstanceAdvertisement wire;
    protocol::v13::WriteInstanceAdvertisement(original, &wire);
    EXPECT_EQ(wire.plugin().definition().limits().max_running(), 8U);
    EXPECT_EQ(wire.plugin().max_running(), 2U);
    EXPECT_EQ(wire.plugin().max_live_sessions(), 7U);
    EXPECT_EQ(wire.plugin().definition().operations_size(), 2);
    ASSERT_EQ(wire.plugin().enabled_operations_size(), 1);
    EXPECT_EQ(wire.plugin().enabled_operations(0).max_input_size(), 16U);
    EXPECT_EQ(wire.plugin().enabled_operations(0).max_result_size(), 32U);
    std::string error;
    const auto decoded = protocol::v13::ReadInstanceAdvertisement(wire, error);
    if (!decoded) {
        FAIL() << error;
        return;
    }
    ASSERT_FALSE(decoded->advertisement.Validate());
    EXPECT_EQ(*decoded, original);
    const auto* enabled = decoded->advertisement.FindOperation("orchestrate");
    ASSERT_NE(enabled, nullptr);
    EXPECT_EQ(enabled->operation.inputEncoding, PayloadEncoding::kJson);
    EXPECT_EQ(decoded->advertisement.FindOperation("calculate"), nullptr);
}

TEST(ExecutionCodecTest, ProcessIdentityIsOptionalForOldSendersButMustBeACompleteBoundedPair)
{
    auto wire = InstanceAdvertisement();
    std::string error;
    ASSERT_TRUE(protocol::v13::ReadInstanceAdvertisement(wire, error));
    wire.set_process_id(123);
    EXPECT_FALSE(protocol::v13::ReadInstanceAdvertisement(wire, error));
    wire.set_process_start_ticks(456);
    auto decoded = protocol::v13::ReadInstanceAdvertisement(wire, error);
    if (!decoded) {
        FAIL() << error;
        return;
    }
    EXPECT_EQ(decoded->processId, 123U);
    EXPECT_EQ(decoded->processStartTicks, 456U);
    wire.set_process_id(0);
    EXPECT_FALSE(protocol::v13::ReadInstanceAdvertisement(wire, error));
    wire.set_process_id(std::numeric_limits<std::uint32_t>::max());
    EXPECT_FALSE(protocol::v13::ReadInstanceAdvertisement(wire, error));
    wire.set_process_id(123);
    wire.set_process_start_ticks(std::numeric_limits<std::uint64_t>::max());
    EXPECT_FALSE(protocol::v13::ReadInstanceAdvertisement(wire, error));
}

TEST(ExecutionCodecTest, EnabledNameMustResolveToOneCompletePublishedOperationDuringDecoding)
{
    auto wire = InstanceAdvertisement();
    wire.mutable_plugin()->mutable_enabled_operations(0)->set_operation("not_published");
    std::string error;
    EXPECT_FALSE(protocol::v13::ReadInstanceAdvertisement(wire, error));
    EXPECT_NE(error.find("完整发布合同"), std::string::npos);
}

TEST(ExecutionCodecTest, AdvertisementRejectsOversizedStringsBeforeConstructingBusinessValues)
{
    auto wire = InstanceAdvertisement();
    auto* definition = wire.mutable_plugin()->mutable_definition();
    const std::vector<std::pair<std::string*, std::size_t>> fields{
        {definition->mutable_plugin_id(), kMaxPluginIdBytes},
        {definition->mutable_display_name(), kMaxPluginDisplayNameBytes},
        {definition->mutable_version(), kMaxPluginVersionBytes},
        {definition->mutable_operations(0)->mutable_name(), kMaxPluginOperationNameBytes},
        {wire.mutable_plugin()->mutable_enabled_operations(0)->mutable_operation(), kMaxPluginOperationNameBytes},
        {wire.mutable_instance_name(), kMaxPluginInstanceNameBytes},
        {wire.mutable_instance_id(), 36},
        {wire.mutable_endpoint(), 259},
    };
    for (const auto& [field, maxBytes] : fields) {
        auto original = *field;
        *field = std::string(maxBytes + 1, 'x');
        std::string error;
        EXPECT_FALSE(protocol::v13::ReadInstanceAdvertisement(wire, error));
        EXPECT_FALSE(error.empty());
        *field = std::move(original);
    }
}

TEST(ExecutionCodecTest, AdvertisementAcceptsMetadataAtEveryLengthLimit)
{
    auto wire = InstanceAdvertisement();
    auto* definition = wire.mutable_plugin()->mutable_definition();
    definition->set_plugin_id(std::string(kMaxPluginIdBytes, 'p'));
    definition->set_display_name(std::string(kMaxPluginDisplayNameBytes, 'd'));
    definition->set_version(std::string(kMaxPluginVersionBytes, '1'));
    const std::string operation(kMaxPluginOperationNameBytes, 'o');
    definition->mutable_operations(0)->set_name(operation);
    wire.mutable_plugin()->mutable_enabled_operations(0)->set_operation(operation);
    wire.set_instance_name(std::string(kMaxPluginInstanceNameBytes, 'i'));
    const auto hostname =
        std::string(63, 'a') + "." + std::string(63, 'b') + "." + std::string(63, 'c') + "." + std::string(61, 'd');
    wire.set_endpoint(hostname + ":65535");
    ASSERT_EQ(wire.endpoint().size(), 259U);
    std::string error;
    const auto decoded = protocol::v13::ReadInstanceAdvertisement(wire, error);
    if (!decoded) {
        FAIL() << error;
        return;
    }
    EXPECT_FALSE(decoded->advertisement.Validate());
    EXPECT_EQ(decoded->advertisement.displayName, definition->display_name());
    EXPECT_EQ(decoded->rpcEndpoint, wire.endpoint());
    wire.set_endpoint(hostname + ":065535");
    EXPECT_FALSE(protocol::v13::ReadInstanceAdvertisement(wire, error));
}

TEST(ExecutionCodecTest, AdvertisementRejectsDnsLabelsWithLeadingOrTrailingHyphens)
{
    auto wire = InstanceAdvertisement();
    for (const auto* endpoint :
         {"-worker.example:9200", "worker-.example:9200", "worker.-example:9200", "worker.example-:9200"}) {
        SCOPED_TRACE(endpoint);
        wire.set_endpoint(endpoint);
        std::string error;
        EXPECT_FALSE(protocol::v13::ReadInstanceAdvertisement(wire, error));
        EXPECT_FALSE(error.empty());
    }
    wire.set_endpoint("worker-1.example:9200");
    std::string error;
    EXPECT_TRUE(protocol::v13::ReadInstanceAdvertisement(wire, error));
}

TEST(ExecutionCodecTest, ChildWireDoesNotEncodeLocalLengthCacheOrInstanceResultLimit)
{
    TaskStreamChildRequest child;
    workflow::v13::ChildTaskHeader wire;
    EXPECT_NO_THROW(protocol::v13::WriteChildMetadata(child, {}, {}, &wire));
    const auto first = wire.SerializeAsString();
    child.request.inputSize = 1234;
    child.request.maxResultSize = 5678;
    protocol::v13::WriteChildMetadata(child, {}, {}, &wire);
    EXPECT_EQ(wire.SerializeAsString(), first);
}

TEST(ExecutionCodecTest, ExistingTaskCommandsContainOnlyReferences)
{
    const auto* fields = task::v13::TaskReference::descriptor();
    EXPECT_EQ(fields->field_count(), 3);
    EXPECT_NE(fields->FindFieldByName("task_id"), nullptr);
    EXPECT_NE(fields->FindFieldByName("plugin_instance_id"), nullptr);
    EXPECT_NE(fields->FindFieldByName("expected_node_instance_id"), nullptr);
    const auto* service = task::v13::PluginTaskService::descriptor();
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
    execution::v13::ExecutionState wire;
    protocol::v13::WriteExecutionState(state, &wire);
    auto decoded = protocol::v13::ReadExecutionState(wire);
    if (!decoded || !decoded->progress) {
        FAIL() << "执行状态应包含完整进度";
        return;
    }
    EXPECT_EQ(decoded->progress->revision, 17U);
    wire.set_progress_stage("");
    EXPECT_FALSE(protocol::v13::ReadExecutionState(wire));
    wire.set_progress_stage(std::string(129, 'x'));
    EXPECT_FALSE(protocol::v13::ReadExecutionState(wire));
    wire.set_progress_stage("Calculating");
    wire.set_progress_completed(4);
    wire.set_progress_total(3);
    EXPECT_FALSE(protocol::v13::ReadExecutionState(wire));
}
TEST(ExecutionCodecTest, QueryFailuresRejectInvalidErrorsWithoutInventingExecutionFacts)
{
    task::v13::QueryTaskDeliveryResponse response;
    auto empty = protocol::v13::ReadTaskDeliveryResponse(response);
    ASSERT_TRUE(std::holds_alternative<TaskReport>(empty));
    EXPECT_TRUE(std::get<TaskReport>(empty).ExecutionMayContinue());
    EXPECT_EQ(std::get<TaskReport>(empty).Code(), execution_contract::ExecutionCode::kTransportFailure);
    response.set_state(task::v13::AUTHORIZED);
    auto authorized = protocol::v13::ReadTaskDeliveryResponse(response);
    ASSERT_TRUE(std::holds_alternative<task::v13::TaskDeliveryState>(authorized));
    EXPECT_EQ(std::get<task::v13::TaskDeliveryState>(authorized), task::v13::AUTHORIZED);
    // 故意构造未知交付状态，验证查询边界不会将它解释为已授权。
    // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange)
    const auto unknownDeliveryState = static_cast<task::v13::TaskDeliveryState>(77);
    for (const auto state : {task::v13::DELIVERY_UNSPECIFIED, unknownDeliveryState}) {
        response.set_state(state);
        EXPECT_TRUE(std::holds_alternative<TaskReport>(protocol::v13::ReadTaskDeliveryResponse(response)));
    }
    protocol::v13::WriteExecutionError(
        {execution_contract::ExecutionCode::kInstanceMismatch, {}, 17, execution_contract::ExecutionFact::kNotStarted},
        "旧接收实例", response.mutable_error()
    );
    auto rejected = protocol::v13::ReadTaskDeliveryResponse(response);
    ASSERT_TRUE(std::holds_alternative<TaskReport>(rejected));
    const auto& report = std::get<TaskReport>(rejected);
    EXPECT_EQ(report.Code(), execution_contract::ExecutionCode::kInstanceMismatch);
    EXPECT_TRUE(report.ExecutionMayContinue());
    EXPECT_FALSE(report.WasNotStarted());
    EXPECT_EQ(report.message, "旧接收实例");
    execution_contract::ExecutionFailure failure;
    std::string message;
    const auto valid = response.error();
    // 故意构造未知线上错误码，验证错误解码边界拒绝非法枚举。
    // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange)
    const auto unknownErrorCode = static_cast<execution::v13::ExecutionError::Code>(77);
    for (const auto code :
         {execution::v13::ExecutionError::SUCCEEDED, execution::v13::ExecutionError::CODE_UNSPECIFIED, unknownErrorCode
         }) {
        *response.mutable_error() = valid;
        response.mutable_error()->set_code(code);
        EXPECT_FALSE(protocol::v13::ReadExecutionError(response.error(), failure, message));
    }
    *response.mutable_error() = valid;
    response.mutable_error()->set_message(std::string(protocol::v13::kMaxMessageBytes + 1, 'm'));
    EXPECT_FALSE(protocol::v13::ReadExecutionError(response.error(), failure, message));
    *response.mutable_error() = valid;
    response.mutable_error()->set_diagnostics(std::string(protocol::v13::kMaxDiagnosticBytes + 1, 'd'));
    EXPECT_FALSE(protocol::v13::ReadExecutionError(response.error(), failure, message));
}

TEST(ExecutionCodecTest, StateQueriesDistinguishUnknownErrorsAndMalformedResponses)
{
    const auto taskId = GenerateUuidV4();
    execution::v13::ExecutionStateResponse response;
    EXPECT_TRUE(std::holds_alternative<std::string>(protocol::v13::ReadExecutionStateResponse(response, taskId)));
    response.set_unknown(false);
    EXPECT_TRUE(std::holds_alternative<std::string>(protocol::v13::ReadExecutionStateResponse(response, taskId)));
    response.set_unknown(true);
    EXPECT_TRUE(std::holds_alternative<std::monostate>(protocol::v13::ReadExecutionStateResponse(response, taskId)));
    protocol::v13::WriteExecutionError(
        {execution_contract::ExecutionCode::kInstanceMismatch, {}, {}, execution_contract::ExecutionFact::kMayContinue},
        "实例已换代", response.mutable_error()
    );
    auto rejected = protocol::v13::ReadExecutionStateResponse(response, taskId);
    ASSERT_TRUE(std::holds_alternative<std::string>(rejected));
    EXPECT_NE(std::get<std::string>(rejected).find("INSTANCE_MISMATCH"), std::string::npos);
    protocol::v13::WriteExecutionState(
        {taskId, execution_contract::ExecutionPhase::kDrained, {}, {}, {}}, response.mutable_state()
    );
    auto known = protocol::v13::ReadExecutionStateResponse(response, taskId);
    ASSERT_TRUE(std::holds_alternative<execution_contract::ExecutionState>(known));
    EXPECT_EQ(std::get<execution_contract::ExecutionState>(known).phase, execution_contract::ExecutionPhase::kDrained);
    response.mutable_state()->set_task_id(GenerateUuidV4());
    EXPECT_TRUE(std::holds_alternative<std::string>(protocol::v13::ReadExecutionStateResponse(response, taskId)));
}
}  // namespace
TEST(ExecutionCodecTest, ErrorWriterRejectsUnknownCodeWithoutEnumRoundTrip)
{
    execution::v13::ExecutionError wire;
    execution_contract::ExecutionFailure invalid;
    // 故意绕过正式构造入口，验证错误写入边界拒绝未知状态码。
    // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange)
    const auto unknownCode = static_cast<execution_contract::ExecutionCode>(999);
    invalid.code = unknownCode;
    EXPECT_THROW(protocol::v13::WriteExecutionError(invalid, "错误", &wire), std::invalid_argument);
    invalid.code = execution_contract::ExecutionCode::kSucceeded;
    EXPECT_THROW(protocol::v13::WriteExecutionError(invalid, "错误", &wire), std::invalid_argument);
}

}  // namespace dcp
