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
    dcp::workflow::SelectedOperation selected;
    selected.GetReflection()->MutableUnknownFields(&selected)->AddVarint(1000, 42);
    protocol::WriteSelectedOperation(contract, 500, &selected);
    EXPECT_EQ(selected.target().plugin_id(), "test.plugin");
    EXPECT_EQ(selected.target().exact_version(), "1.2.3");
    EXPECT_EQ(selected.target().operation(), "solve");
    EXPECT_EQ(selected.input_encoding(), dcp::execution::JSON);
    EXPECT_EQ(selected.output_encoding(), dcp::execution::BINARY);
    EXPECT_EQ(selected.plugin_instance_id(), contract.pluginInstanceId);
    EXPECT_EQ(selected.max_result_size(), 8192U);
    EXPECT_EQ(selected.remaining_timeout(), 500U);
    EXPECT_EQ(selected.GetReflection()->GetUnknownFields(selected).field_count(), 0);
    TaskStreamChildRequest child;
    child.request = contract.request;
    child.operation = {"test.plugin", "solve"};
    const auto decoded = protocol::ReadSelectedOperation(selected, child, started, started + 100ms, 1000);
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
    dcp::workflow::SelectedOperation selected;
    selected.mutable_target()->set_plugin_id("test.plugin");
    selected.mutable_target()->set_exact_version("1.0");
    selected.mutable_target()->set_operation("solve");
    selected.set_plugin_instance_id(GenerateUuidV4());
    selected.set_input_encoding(dcp::execution::JSON);
    selected.set_output_encoding(dcp::execution::BINARY);
    selected.set_max_result_size(4096);
    selected.set_remaining_timeout(500);
    auto decoded = protocol::ReadSelectedOperation(selected, child, started, started + 100ms, 1000);
    ASSERT_TRUE(std::holds_alternative<TaskStreamContract>(decoded));
    const auto& contract = std::get<TaskStreamContract>(decoded);
    EXPECT_EQ(contract.request.maxResultSize, 4096U);
    EXPECT_EQ(contract.request.inputSize, 0U);
    EXPECT_EQ(contract.request.deadline, started + 500ms);
    EXPECT_EQ(contract.selection, (PluginSelection{{"test.plugin", "1.0"}, "solve"}));
    EXPECT_EQ(contract.pluginInstanceId, selected.plugin_instance_id());

    const auto invalid = [&](const dcp::workflow::SelectedOperation& candidate) {
        const auto result = protocol::ReadSelectedOperation(candidate, child, started, started + 100ms, 1000);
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
    changed.set_input_encoding(static_cast<dcp::execution::PayloadEncoding>(0));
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
    const auto late = protocol::ReadSelectedOperation(selected, child, started, started + 500ms, 1000);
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
    EXPECT_EQ(protocol::WritePayloadEncoding(PayloadEncoding::kBinary), dcp::execution::BINARY);
    EXPECT_EQ(protocol::ReadPayloadEncoding(dcp::execution::BINARY), PayloadEncoding::kBinary);
}

TEST(ExecutionCodecTest, EnumWritersRejectUnknownValuesRatherThanInventingAValidDefault)
{
    for (const auto encoding :
         {PayloadEncoding::kJson, PayloadEncoding::kProtobuf, PayloadEncoding::kBinary, PayloadEncoding::kCbor}) {
        EXPECT_EQ(protocol::ReadPayloadEncoding(protocol::WritePayloadEncoding(encoding)), encoding);
    }
    EXPECT_THROW(protocol::WritePayloadEncoding(PayloadEncoding::kUnspecified), std::invalid_argument);
    // 故意构造未知编码，验证写入边界拒绝非法枚举。
    // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange)
    const auto unknownEncoding = static_cast<PayloadEncoding>(77);
    EXPECT_THROW(protocol::WritePayloadEncoding(unknownEncoding), std::invalid_argument);
    dcp::execution::ExecutionState state;
    // 故意构造未知阶段，验证写入边界拒绝非法枚举。
    // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange)
    const auto unknownPhase = static_cast<execution_contract::ExecutionPhase>(77);
    EXPECT_THROW(
        protocol::WriteExecutionState({GenerateUuidV4(), unknownPhase, {}, {}, {}}, &state), std::invalid_argument
    );
}

TEST(ExecutionCodecTest, RegisteredOperationsHaveNoVisibilityField)
{
    const auto* operation = dcp::common::PluginOperation::descriptor();
    EXPECT_EQ(operation->FindFieldByName("visibility"), nullptr);
    EXPECT_TRUE(operation->IsReservedNumber(5));
    EXPECT_TRUE(operation->IsReservedName("visibility"));
    EXPECT_EQ(operation->FindFieldByName("kind"), nullptr);
    EXPECT_TRUE(operation->IsReservedNumber(4));
    EXPECT_TRUE(operation->IsReservedName("kind"));
}

TEST(ExecutionCodecTest, PublicV13RetiresReleaseAndBodyDigestFields)
{
    const auto* target = dcp::execution::ExecutionTarget::descriptor();
    EXPECT_EQ(target->FindFieldByName("package_digest"), nullptr);
    EXPECT_TRUE(target->IsReservedNumber(3));
    const auto* publication = dcp::common::PluginPublication::descriptor();
    EXPECT_EQ(publication->FindFieldByName("package_digest"), nullptr);
    EXPECT_TRUE(publication->IsReservedNumber(6));
    const auto* body = dcp::task::PayloadHeader::descriptor();
    EXPECT_EQ(body->FindFieldByName("sha256"), nullptr);
    EXPECT_TRUE(body->IsReservedNumber(3));
}

execution_contract::ExecutionAssignment Assignment()
{
    return {
        {{"test.plugin", "1.0"}, "solve"},
        {GenerateUuidV4(), GenerateUuidV4(), GenerateUuidV4(), GenerateUuidV4(), GenerateUuidV4()},
        "request-1",
        PayloadEncoding::kJson
    };
}

dcp::common::PluginInstanceAdvertisement InstanceAdvertisement()
{
    const auto definition = test::MakePublication(
        {"test.plugin", "1.0"}, "测试插件", {{"solve", PayloadEncoding::kJson, PayloadEncoding::kJson}}
    );
    dcp::common::PluginInstanceAdvertisement wire;
    protocol::WriteInstanceAdvertisement(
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
    dcp::task::DeliveryOutcome wire;
    protocol::WriteTaskReport(bound.requestId, report, &wire);
    const auto* fields = wire.delivered().GetDescriptor();
    EXPECT_EQ(fields->FindFieldByName("data"), nullptr);
    EXPECT_EQ(fields->FindFieldByName("output"), nullptr);
    EXPECT_EQ(fields->FindFieldByName("reference"), nullptr);
    auto decodedResult = protocol::ReadTaskReport(wire, bound.requestId, selection, encoding);
    ASSERT_TRUE(std::holds_alternative<TaskReport>(decodedResult));
    const auto& decoded = std::get<TaskReport>(decodedResult);
    ASSERT_TRUE(decoded.IsSucceeded());
    EXPECT_EQ(std::get<TaskDelivered>(decoded.value).size, 1024 * 1024 + 3U);
    EXPECT_EQ(std::get<TaskDelivered>(decoded.value).receipt.pluginInstanceId, instance);
    const auto valid = wire;
    wire.set_request_id("different-request");
    EXPECT_TRUE(std::holds_alternative<std::string>(protocol::ReadTaskReport(wire, bound.requestId, selection, encoding)
    ));
    wire = valid;
    wire.mutable_delivered()->set_plugin_instance_id("invalid-instance");
    EXPECT_TRUE(std::holds_alternative<std::string>(protocol::ReadTaskReport(wire, bound.requestId, selection, encoding)
    ));
    wire = valid;
    wire.mutable_delivered()->set_encoding(dcp::execution::BINARY);
    EXPECT_TRUE(std::holds_alternative<std::string>(protocol::ReadTaskReport(wire, bound.requestId, selection, encoding)
    ));
    auto withoutExpectedResult = protocol::ReadTaskReport(wire, bound.requestId, selection, std::nullopt);
    ASSERT_TRUE(std::holds_alternative<TaskReport>(withoutExpectedResult));
    const auto& withoutExpected = std::get<TaskReport>(withoutExpectedResult);
    ASSERT_TRUE(withoutExpected.IsSucceeded());
    EXPECT_EQ(std::get<TaskDelivered>(withoutExpected.value).encoding, PayloadEncoding::kBinary);
    auto* delivered = wire.mutable_delivered();
    delivered->GetReflection()->SetEnumValue(delivered, delivered->GetDescriptor()->FindFieldByName("encoding"), 999);
    EXPECT_TRUE(
        std::holds_alternative<std::string>(protocol::ReadTaskReport(wire, bound.requestId, selection, std::nullopt))
    );
    wire = valid;
    wire.mutable_delivered()->mutable_target()->set_operation("different");
    EXPECT_TRUE(std::holds_alternative<std::string>(protocol::ReadTaskReport(wire, bound.requestId, selection, encoding)
    ));
}

TEST(ExecutionCodecTest, DeliveryProtocolHasNoSecondBodyOrLegacyExecutionMethods)
{
    const auto* report = dcp::task::DeliveryOutcome::descriptor();
    EXPECT_EQ(report->FindFieldByName("data"), nullptr);
    EXPECT_EQ(report->FindFieldByName("input"), nullptr);
    EXPECT_EQ(report->FindFieldByName("protocol_version"), nullptr);
    EXPECT_EQ(dcp::task::TaskStreamFrame::descriptor()->FindFieldByName("request_id"), nullptr);
    EXPECT_EQ(dcp::task::PayloadHeader::descriptor()->FindFieldByName("encoding"), nullptr);
    EXPECT_EQ(dcp::task::PluginTaskService::descriptor()->FindMethodByName("InvokeChild"), nullptr);
    EXPECT_EQ(dcp::task::PluginTaskService::descriptor()->FindMethodByName("FetchTask"), nullptr);
    EXPECT_NE(dcp::task::PluginExecutionService::descriptor()->FindMethodByName("ExecuteTask"), nullptr);
}

TEST(ExecutionCodecTest, DeliveryFailurePreservesFactsAndRejectsUnknownFact)
{
    dcp::task::DeliveryOutcome wire;
    const TaskReport report{
        execution_contract::ExecutionFailure{
            execution_contract::ExecutionCode::kUnavailable, "独立诊断", 17,
            execution_contract::ExecutionFact::kNotStarted
        },
        "接纳前拒绝"
    };
    protocol::WriteTaskReport("request", report, &wire);
    auto decodedResult = protocol::ReadTaskReport(wire, "request", {}, {});
    ASSERT_TRUE(std::holds_alternative<TaskReport>(decodedResult));
    const auto& decoded = std::get<TaskReport>(decodedResult);
    EXPECT_EQ(decoded.Code(), execution_contract::ExecutionCode::kUnavailable);
    EXPECT_TRUE(decoded.WasNotStarted());
    EXPECT_EQ(std::get<execution_contract::ExecutionFailure>(decoded.value).externalCode, 17);
    EXPECT_EQ(std::get<execution_contract::ExecutionFailure>(decoded.value).diagnostics, "独立诊断");
    wire.mutable_error()->GetReflection()->SetEnumValue(
        wire.mutable_error(), wire.error().GetDescriptor()->FindFieldByName("fact"), 77
    );
    const auto invalid = protocol::ReadTaskReport(wire, "request", {}, {});
    ASSERT_TRUE(std::holds_alternative<std::string>(invalid));
    EXPECT_FALSE(std::get<std::string>(invalid).empty());
}

TEST(ExecutionCodecTest, AssignmentCarriesOnlyFrozenTaskFactsAndRejectsInvalidBoundaries)
{
    auto bound = Assignment();
    dcp::task::TaskAssignment wire;
    protocol::WriteAssignment(bound, std::chrono::steady_clock::now() + std::chrono::seconds(1), &wire);
    std::string error;
    const auto decoded = protocol::ReadAssignment(wire, error);
    if (!decoded) {
        FAIL() << error;
        return;
    }
    EXPECT_EQ(decoded->selection, bound.selection);
    EXPECT_EQ(decoded->binding.taskId, bound.binding.taskId);
    const std::string opaqueRequestId("请求\0编号", 13);
    wire.set_request_id(opaqueRequestId);
    const auto opaque = protocol::ReadAssignment(wire, error);
    if (!opaque) {
        FAIL() << error;
        return;
    }
    EXPECT_EQ(opaque->requestId, opaqueRequestId);
    for (const auto& requestId : {std::string{}, std::string(129, 'a')}) {
        wire.set_request_id(requestId);
        EXPECT_FALSE(protocol::ReadAssignment(wire, error));
    }
    wire.set_request_id(bound.requestId);
    for (const auto* field :
         {"input_encoding", "input_size", "max_result_size", "call", "input_schema", "protocol_version",
          "input_payload", "data_reference"}) {
        EXPECT_EQ(wire.GetDescriptor()->FindFieldByName(field), nullptr);
    }
    wire.set_remaining_timeout(0);
    EXPECT_FALSE(protocol::ReadAssignment(wire, error));
    protocol::WriteAssignment(bound, std::chrono::steady_clock::now() + std::chrono::seconds(1), &wire);
    wire.mutable_binding()->set_plugin_instance_id("无效实例");
    EXPECT_FALSE(protocol::ReadAssignment(wire, error));
}

TEST(ExecutionCodecTest, ChildHeaderCarriesOnlyTargetParentReferenceAndDeadline)
{
    const auto bound = Assignment();
    TaskStreamChildRequest child;
    child.operation = {bound.selection.release.pluginId, bound.selection.operation};
    child.caller = {bound.binding.taskId, bound.binding.pluginInstanceId, bound.binding.nodeInstanceId};
    child.request = {bound.requestId, 4096, 4096, 8192, std::chrono::steady_clock::now() + std::chrono::seconds(1)};
    dcp::workflow::ChildTaskHeader wire;
    protocol::WriteChildMetadata(child, child.caller.pluginInstanceId, child.caller.nodeInstanceId, &wire);
    const auto receivedAt = std::chrono::steady_clock::now();
    std::string error;
    const auto decoded = protocol::ReadChildMetadata(wire, receivedAt, error);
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
    const auto opaque = protocol::ReadChildMetadata(wire, receivedAt, error);
    if (!opaque) {
        FAIL() << error;
        return;
    }
    EXPECT_EQ(opaque->request.requestId, opaqueRequestId);
    for (const auto& requestId : {std::string{}, std::string(129, 'a')}) {
        wire.set_request_id(requestId);
        EXPECT_FALSE(protocol::ReadChildMetadata(wire, receivedAt, error));
    }
    wire.set_request_id(child.request.requestId);
    wire.set_caller_task_id("非法身份");
    EXPECT_FALSE(protocol::ReadChildMetadata(wire, receivedAt, error));
}

TEST(ExecutionCodecTest, PublicationUsesSharedDefinitionAndRetiresSourceFields)
{
    const auto definition = test::MakePublication(
        {"test.plugin", "1.0"}, "测试插件", {{"solve", PayloadEncoding::kJson, PayloadEncoding::kJson}}
    );
    dcp::common::PluginInstanceAdvertisement wire;
    protocol::WriteInstanceAdvertisement(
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
    const auto decoded = protocol::ReadInstanceAdvertisement(wire, error);
    if (!decoded) {
        FAIL() << error;
        return;
    }
    EXPECT_EQ(decoded->advertisement, test::ConfigureSingleOperation(definition, "solve", 1, 1));
    wire.mutable_plugin()->mutable_definition()->add_operations()->CopyFrom(wire.plugin().definition().operations(0));
    const auto duplicate = protocol::ReadInstanceAdvertisement(wire, error);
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
    dcp::common::PluginInstanceAdvertisement wire;
    protocol::WriteInstanceAdvertisement(original, &wire);
    EXPECT_EQ(wire.plugin().definition().limits().max_running(), 8U);
    EXPECT_EQ(wire.plugin().max_running(), 2U);
    EXPECT_EQ(wire.plugin().max_live_sessions(), 7U);
    EXPECT_EQ(wire.plugin().definition().operations_size(), 2);
    ASSERT_EQ(wire.plugin().enabled_operations_size(), 1);
    EXPECT_EQ(wire.plugin().enabled_operations(0).max_input_size(), 16U);
    EXPECT_EQ(wire.plugin().enabled_operations(0).max_result_size(), 32U);
    std::string error;
    const auto decoded = protocol::ReadInstanceAdvertisement(wire, error);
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
    ASSERT_TRUE(protocol::ReadInstanceAdvertisement(wire, error));
    wire.set_process_id(123);
    EXPECT_FALSE(protocol::ReadInstanceAdvertisement(wire, error));
    wire.set_process_start_ticks(456);
    auto decoded = protocol::ReadInstanceAdvertisement(wire, error);
    if (!decoded) {
        FAIL() << error;
        return;
    }
    EXPECT_EQ(decoded->processId, 123U);
    EXPECT_EQ(decoded->processStartTicks, 456U);
    wire.set_process_id(0);
    EXPECT_FALSE(protocol::ReadInstanceAdvertisement(wire, error));
    wire.set_process_id(std::numeric_limits<std::uint32_t>::max());
    EXPECT_FALSE(protocol::ReadInstanceAdvertisement(wire, error));
    wire.set_process_id(123);
    wire.set_process_start_ticks(std::numeric_limits<std::uint64_t>::max());
    EXPECT_FALSE(protocol::ReadInstanceAdvertisement(wire, error));
}

TEST(ExecutionCodecTest, EnabledNameMustResolveToOneCompletePublishedOperationDuringDecoding)
{
    auto wire = InstanceAdvertisement();
    wire.mutable_plugin()->mutable_enabled_operations(0)->set_operation("not_published");
    std::string error;
    EXPECT_FALSE(protocol::ReadInstanceAdvertisement(wire, error));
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
        EXPECT_FALSE(protocol::ReadInstanceAdvertisement(wire, error));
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
    const auto decoded = protocol::ReadInstanceAdvertisement(wire, error);
    if (!decoded) {
        FAIL() << error;
        return;
    }
    EXPECT_FALSE(decoded->advertisement.Validate());
    EXPECT_EQ(decoded->advertisement.displayName, definition->display_name());
    EXPECT_EQ(decoded->rpcEndpoint, wire.endpoint());
    wire.set_endpoint(hostname + ":065535");
    EXPECT_FALSE(protocol::ReadInstanceAdvertisement(wire, error));
}

TEST(ExecutionCodecTest, AdvertisementRejectsEmbeddedNulInEndpoints)
{
    using namespace std::string_literals;
    auto wire = InstanceAdvertisement();
    for (const auto& endpoint : {"192.0.2.10\0ignored:8720"s, "[::1\0ignored]:8720"s}) {
        SCOPED_TRACE(endpoint);
        wire.set_endpoint(endpoint);
        std::string error;
        EXPECT_FALSE(protocol::ReadInstanceAdvertisement(wire, error));
        EXPECT_FALSE(error.empty());
    }
    wire.set_endpoint("127.0.0.1:8720");
    std::string error;
    EXPECT_TRUE(protocol::ReadInstanceAdvertisement(wire, error));
}

TEST(ExecutionCodecTest, AdvertisementRejectsDnsLabelsWithLeadingOrTrailingHyphens)
{
    auto wire = InstanceAdvertisement();
    for (const auto* endpoint :
         {"-worker.example:9200", "worker-.example:9200", "worker.-example:9200", "worker.example-:9200"}) {
        SCOPED_TRACE(endpoint);
        wire.set_endpoint(endpoint);
        std::string error;
        EXPECT_FALSE(protocol::ReadInstanceAdvertisement(wire, error));
        EXPECT_FALSE(error.empty());
    }
    wire.set_endpoint("worker-1.example:9200");
    std::string error;
    EXPECT_TRUE(protocol::ReadInstanceAdvertisement(wire, error));
}

TEST(ExecutionCodecTest, ChildWireDoesNotEncodeLocalLengthCacheOrInstanceResultLimit)
{
    TaskStreamChildRequest child;
    dcp::workflow::ChildTaskHeader wire;
    EXPECT_NO_THROW(protocol::WriteChildMetadata(child, {}, {}, &wire));
    const auto first = wire.SerializeAsString();
    child.request.inputSize = 1234;
    child.request.maxResultSize = 5678;
    protocol::WriteChildMetadata(child, {}, {}, &wire);
    EXPECT_EQ(wire.SerializeAsString(), first);
}

TEST(ExecutionCodecTest, ExistingTaskCommandsContainOnlyReferences)
{
    const auto* fields = dcp::task::TaskReference::descriptor();
    EXPECT_EQ(fields->field_count(), 3);
    EXPECT_NE(fields->FindFieldByName("task_id"), nullptr);
    EXPECT_NE(fields->FindFieldByName("plugin_instance_id"), nullptr);
    EXPECT_NE(fields->FindFieldByName("expected_node_instance_id"), nullptr);
    const auto* service = dcp::task::PluginTaskService::descriptor();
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
    dcp::execution::ExecutionState wire;
    protocol::WriteExecutionState(state, &wire);
    auto decoded = protocol::ReadExecutionState(wire);
    if (!decoded || !decoded->progress) {
        FAIL() << "执行状态应包含完整进度";
        return;
    }
    EXPECT_EQ(decoded->progress->revision, 17U);
    wire.set_progress_stage("");
    EXPECT_FALSE(protocol::ReadExecutionState(wire));
    wire.set_progress_stage(std::string(129, 'x'));
    EXPECT_FALSE(protocol::ReadExecutionState(wire));
    wire.set_progress_stage("Calculating");
    wire.set_progress_completed(4);
    wire.set_progress_total(3);
    EXPECT_FALSE(protocol::ReadExecutionState(wire));
}
TEST(ExecutionCodecTest, ProgressAcceptsAbsentAndBoundaryValues)
{
    dcp::execution::ExecutionState wire;
    wire.set_task_id(GenerateUuidV4());
    wire.set_phase(dcp::execution::ExecutionState::ACCEPTED);
    auto absent = protocol::ReadExecutionState(wire);
    if (!absent) {
        FAIL() << "无进度字段的状态应能解码";
    }
    EXPECT_FALSE(absent->progress);

    wire.set_progress_stage(std::string(128, 'x'));
    wire.set_progress_completed(3);
    wire.set_progress_total(3);
    auto complete = protocol::ReadExecutionState(wire);
    if (!complete || !complete->progress) {
        FAIL() << "边界进度应能解码";
    }
    EXPECT_EQ(complete->progress->stage.size(), 128U);
    EXPECT_EQ(complete->progress->completed, 3U);
    EXPECT_EQ(complete->progress->total, 3U);

    wire.set_progress_total(0);
    auto unknownTotal = protocol::ReadExecutionState(wire);
    if (!unknownTotal || !unknownTotal->progress) {
        FAIL() << "未知总量进度应能解码";
    }
    EXPECT_EQ(unknownTotal->progress->completed, 3U);
    EXPECT_EQ(unknownTotal->progress->total, 0U);
}

TEST(ExecutionCodecTest, QueryFailuresRejectInvalidErrorsWithoutInventingExecutionFacts)
{
    dcp::task::QueryTaskDeliveryResponse response;
    auto empty = protocol::ReadTaskDeliveryResponse(response);
    ASSERT_TRUE(std::holds_alternative<TaskReport>(empty));
    EXPECT_TRUE(std::get<TaskReport>(empty).ExecutionMayContinue());
    EXPECT_EQ(std::get<TaskReport>(empty).Code(), execution_contract::ExecutionCode::kTransportFailure);
    response.set_state(dcp::task::AUTHORIZED);
    auto authorized = protocol::ReadTaskDeliveryResponse(response);
    ASSERT_TRUE(std::holds_alternative<dcp::task::TaskDeliveryState>(authorized));
    EXPECT_EQ(std::get<dcp::task::TaskDeliveryState>(authorized), dcp::task::AUTHORIZED);
    // 故意构造未知交付状态，验证查询边界不会将它解释为已授权。
    // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange)
    const auto unknownDeliveryState = static_cast<dcp::task::TaskDeliveryState>(77);
    for (const auto state : {dcp::task::DELIVERY_UNSPECIFIED, unknownDeliveryState}) {
        response.set_state(state);
        EXPECT_TRUE(std::holds_alternative<TaskReport>(protocol::ReadTaskDeliveryResponse(response)));
    }
    protocol::WriteExecutionError(
        {execution_contract::ExecutionCode::kInstanceMismatch, {}, 17, execution_contract::ExecutionFact::kNotStarted},
        "旧接收实例", response.mutable_error()
    );
    auto rejected = protocol::ReadTaskDeliveryResponse(response);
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
    const auto unknownErrorCode = static_cast<dcp::execution::ExecutionError::Code>(77);
    for (const auto code :
         {dcp::execution::ExecutionError::SUCCEEDED, dcp::execution::ExecutionError::CODE_UNSPECIFIED, unknownErrorCode
         }) {
        *response.mutable_error() = valid;
        response.mutable_error()->set_code(code);
        EXPECT_FALSE(protocol::ReadExecutionError(response.error(), failure, message));
    }
    *response.mutable_error() = valid;
    response.mutable_error()->set_message(std::string(protocol::kMaxMessageBytes + 1, 'm'));
    EXPECT_FALSE(protocol::ReadExecutionError(response.error(), failure, message));
    *response.mutable_error() = valid;
    response.mutable_error()->set_diagnostics(std::string(protocol::kMaxDiagnosticBytes + 1, 'd'));
    EXPECT_FALSE(protocol::ReadExecutionError(response.error(), failure, message));
}

void ExpectEncodedMessages(const std::string& message, const std::string& expected)
{
    SCOPED_TRACE("输入字节数=" + std::to_string(message.size()));
    const execution_contract::ExecutionFailure failure{
        execution_contract::ExecutionCode::kExecutionFailed, {}, 17, execution_contract::ExecutionFact::kMayContinue
    };
    dcp::execution::ExecutionError error;
    protocol::WriteExecutionError(failure, message, &error);
    EXPECT_EQ(error.message(), expected);
    EXPECT_LE(error.message().size(), 4096U);
    EXPECT_EQ(error.code(), dcp::execution::ExecutionError::EXECUTION_FAILED);
    EXPECT_EQ(error.fact(), dcp::execution::ExecutionError::MAY_CONTINUE);
    EXPECT_EQ(error.external_code(), 17);
    dcp::execution::ExecutionError decodedError;
    ASSERT_TRUE(decodedError.ParseFromString(error.SerializeAsString()));
    EXPECT_EQ(decodedError.message(), expected);

    const TaskDelivered delivered{
        PayloadEncoding::kBinary, 23, {{"test.plugin", "1.0"}, "solve", "123e4567-e89b-42d3-a456-426614174000"}
    };
    dcp::task::DeliveryOutcome wire;
    protocol::WriteTaskReport("request", TaskReport{delivered, message}, &wire);
    EXPECT_EQ(wire.delivered().message(), expected);
    EXPECT_EQ(wire.delivered().length(), 23U);
    EXPECT_EQ(wire.delivered().encoding(), dcp::execution::BINARY);
    dcp::task::DeliveryOutcome decodedWire;
    ASSERT_TRUE(decodedWire.ParseFromString(wire.SerializeAsString()));
    auto decoded = protocol::ReadTaskReport(
        decodedWire, "request", {delivered.receipt.target, delivered.receipt.operation}, PayloadEncoding::kBinary
    );
    ASSERT_TRUE(std::holds_alternative<TaskReport>(decoded));
    const auto& report = std::get<TaskReport>(decoded);
    ASSERT_TRUE(report.IsSucceeded());
    EXPECT_EQ(report.message, expected);
    EXPECT_EQ(std::get<TaskDelivered>(report.value), delivered);

    protocol::WriteTaskReport("request", TaskReport{failure, message}, &wire);
    EXPECT_EQ(wire.error().SerializeAsString(), error.SerializeAsString());
}

TEST(ExecutionCodecTest, MessageWritersKeepCompleteCharactersAtTheByteLimit)
{
    for (const std::string character : {"a", "é", "中", "😀"}) {
        SCOPED_TRACE(character);
        for (std::size_t remaining = 0; remaining <= character.size(); ++remaining) {
            const std::string prefix(4096 - remaining, 'x');
            const auto expected = remaining == character.size() ? prefix + character : prefix;
            ExpectEncodedMessages(prefix + character + "tail", expected);
        }
    }
    ExpectEncodedMessages({}, {});
    ExpectEncodedMessages("说明", "说明");
    const auto exactLimit = std::string(4093, 'x') + "中";
    ExpectEncodedMessages(exactLimit, exactLimit);
}

TEST(ExecutionCodecTest, MessageWritersApplyLibraryNoncharacterPolicyOnlyAtOversizedTails)
{
    // 两种有效 UTF-8 编码分别表示 U+FDD0 与 U+1FFFE；它们是库尾部策略排除的 Unicode 非字符。
    for (const std::string character : {"\xEF\xB7\x90", "\xF0\x9F\xBF\xBE"}) {
        SCOPED_TRACE("非字符编码字节数=" + std::to_string(character.size()));
        const std::string prefix(4096 - character.size(), 'x');
        const auto exactLimit = prefix + character;
        ExpectEncodedMessages(character, character);
        ExpectEncodedMessages(exactLimit, exactLimit);
        ExpectEncodedMessages(exactLimit + "tail", prefix);

        // 截断只处理尾部；内部非字符不触发全局清洗。
        const auto insideLimit = character + prefix;
        ExpectEncodedMessages(insideLimit + "tail", insideLimit);
    }
}

TEST(ExecutionCodecTest, ErrorWritersKeepBinaryDiagnosticsSeparateFromMessageTruncation)
{
    const auto shortDiagnostics = std::string("a\0", 2) + static_cast<char>(0xff) + "z";
    auto longDiagnostics = std::string(65537, static_cast<char>(0xff));
    longDiagnostics[1] = '\0';
    longDiagnostics[65535] = '\0';
    for (const auto& diagnostics : {std::string{}, shortDiagnostics, longDiagnostics}) {
        const execution_contract::ExecutionFailure failure{
            execution_contract::ExecutionCode::kExecutionFailed, diagnostics, std::nullopt,
            execution_contract::ExecutionFact::kNotStarted
        };
        const auto message = std::string(4096, 'x') + "中";
        const auto expected = diagnostics.substr(0, 65536);
        dcp::execution::ExecutionError error;
        protocol::WriteExecutionError(failure, message, &error);
        EXPECT_EQ(error.message(), std::string(4096, 'x'));
        EXPECT_EQ(error.diagnostics(), expected);
        EXPECT_EQ(error.fact(), dcp::execution::ExecutionError::NOT_STARTED);
        EXPECT_FALSE(error.has_external_code());
        dcp::execution::ExecutionError decoded;
        ASSERT_TRUE(decoded.ParseFromString(error.SerializeAsString()));
        EXPECT_EQ(decoded.diagnostics(), expected);

        dcp::task::DeliveryOutcome wire;
        protocol::WriteTaskReport("request", TaskReport{failure, message}, &wire);
        EXPECT_EQ(wire.error().diagnostics(), expected);
    }
}
TEST(ExecutionCodecTest, StateQueriesDistinguishUnknownErrorsAndMalformedResponses)
{
    const auto taskId = GenerateUuidV4();
    dcp::execution::ExecutionStateResponse response;
    EXPECT_TRUE(std::holds_alternative<std::string>(protocol::ReadExecutionStateResponse(response, taskId)));
    response.set_unknown(false);
    EXPECT_TRUE(std::holds_alternative<std::string>(protocol::ReadExecutionStateResponse(response, taskId)));
    response.set_unknown(true);
    EXPECT_TRUE(std::holds_alternative<std::monostate>(protocol::ReadExecutionStateResponse(response, taskId)));
    protocol::WriteExecutionError(
        {execution_contract::ExecutionCode::kInstanceMismatch, {}, {}, execution_contract::ExecutionFact::kMayContinue},
        "实例已换代", response.mutable_error()
    );
    auto rejected = protocol::ReadExecutionStateResponse(response, taskId);
    ASSERT_TRUE(std::holds_alternative<std::string>(rejected));
    EXPECT_NE(std::get<std::string>(rejected).find("INSTANCE_MISMATCH"), std::string::npos);
    protocol::WriteExecutionState(
        {taskId, execution_contract::ExecutionPhase::kDrained, {}, {}, {}}, response.mutable_state()
    );
    auto known = protocol::ReadExecutionStateResponse(response, taskId);
    ASSERT_TRUE(std::holds_alternative<execution_contract::ExecutionState>(known));
    EXPECT_EQ(std::get<execution_contract::ExecutionState>(known).phase, execution_contract::ExecutionPhase::kDrained);
    response.mutable_state()->set_task_id(GenerateUuidV4());
    EXPECT_TRUE(std::holds_alternative<std::string>(protocol::ReadExecutionStateResponse(response, taskId)));
}
}  // namespace
TEST(ExecutionCodecTest, ErrorWriterRejectsUnknownCodeWithoutEnumRoundTrip)
{
    dcp::execution::ExecutionError wire;
    execution_contract::ExecutionFailure invalid;
    // 故意绕过正式构造入口，验证错误写入边界拒绝未知状态码。
    // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange)
    const auto unknownCode = static_cast<execution_contract::ExecutionCode>(999);
    invalid.code = unknownCode;
    EXPECT_THROW(protocol::WriteExecutionError(invalid, "错误", &wire), std::invalid_argument);
    invalid.code = execution_contract::ExecutionCode::kSucceeded;
    EXPECT_THROW(protocol::WriteExecutionError(invalid, "错误", &wire), std::invalid_argument);
}

}  // namespace dcp

namespace dcp {
namespace {
TEST(ExecutionCodecTest, AssignmentPreservesSelectedOutputAndRejectsUnknownEncoding)
{
    auto original = Assignment();
    original.selectedOutputEncoding = PayloadEncoding::kBinary;
    dcp::task::TaskAssignment wire;
    protocol::WriteAssignment(original, std::chrono::steady_clock::now() + std::chrono::seconds(1), &wire);
    EXPECT_EQ(wire.selected_output_encoding(), dcp::execution::BINARY);
    std::string error;
    auto decoded = protocol::ReadAssignment(wire, error);
    if (!decoded) {
        FAIL() << error;
    }
    EXPECT_EQ(decoded->selectedOutputEncoding, PayloadEncoding::kBinary);
    wire.clear_selected_output_encoding();
    EXPECT_FALSE(protocol::ReadAssignment(wire, error));
    // 故意构造未知线上枚举，验证解码入口拒绝非法输出编码。
    // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange)
    const auto unknownEncoding = static_cast<dcp::execution::PayloadEncoding>(99);
    wire.set_selected_output_encoding(unknownEncoding);
    EXPECT_FALSE(protocol::ReadAssignment(wire, error));
}
TEST(ExecutionCodecTest, PublicationPreservesAllOutputsAndRejectsMissingCapabilities)
{
    auto wire = InstanceAdvertisement();
    auto* operation = wire.mutable_plugin()->mutable_definition()->mutable_operations(0);
    operation->set_output_encoding(dcp::execution::BINARY);
    operation->set_output_encoding_mask(5);  // JSON | Binary。
    // 合法消息必须经过真正的字节解析，覆盖共享Protobuf库的实际读取路径。
    dcp::common::PluginInstanceAdvertisement parsed;
    ASSERT_TRUE(parsed.ParseFromString(wire.SerializeAsString()));
    EXPECT_EQ(parsed.plugin().definition().operations(0).output_encoding_mask(), 5U);
    std::string error;
    auto decoded = protocol::ReadInstanceAdvertisement(wire, error);
    if (!decoded) {
        FAIL() << error;
    }
    EXPECT_EQ(
        decoded->advertisement.contract.operations.front().outputEncodings,
        (std::vector{PayloadEncoding::kJson, PayloadEncoding::kBinary})
    );
    EXPECT_TRUE(protocol::ReadInstanceAdvertisement(parsed, error));
    operation->clear_output_encoding_mask();
    EXPECT_FALSE(protocol::ReadInstanceAdvertisement(wire, error));
    operation->set_output_encoding_mask(16);  // 未知bit4。
    EXPECT_FALSE(protocol::ReadInstanceAdvertisement(wire, error));
    operation->set_output_encoding_mask(1);  // 未包含默认Binary。
    EXPECT_FALSE(protocol::ReadInstanceAdvertisement(wire, error));
    operation->set_output_encoding_mask(4);  // 单输出Binary。
    EXPECT_TRUE(protocol::ReadInstanceAdvertisement(wire, error));
    operation->set_output_encoding_mask(15);  // 四种已知能力。
    operation->set_output_encoding(dcp::execution::CBOR);
    ASSERT_TRUE(parsed.ParseFromString(wire.SerializeAsString()));
    const auto cbor = protocol::ReadInstanceAdvertisement(parsed, error);
    ASSERT_TRUE(cbor) << error;
    EXPECT_EQ(cbor->advertisement.contract.operations.front().outputEncoding, PayloadEncoding::kCbor);
    EXPECT_EQ(cbor->advertisement.contract.operations.front().outputEncodings.size(), 4U);
    operation->set_output_encoding_mask(8);  // CBOR单输出。
    EXPECT_TRUE(protocol::ReadInstanceAdvertisement(wire, error));
}
}  // namespace
}  // namespace dcp
