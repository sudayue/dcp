#include <string>

#include <gtest/gtest.h>

#include "infra/identity/Uuid.h"
#include "transport/ExecutionV5Codec.h"

namespace dcp {
namespace {

PluginAdvertisement Advertisement()
{
    PluginAdvertisement advertisement;
    auto& definition = advertisement.definition;
    definition.pluginId = "test.workflow";
    definition.displayName = "工作流合同测试";
    definition.version = "4.0.0";
    definition.packageDigest.assign(64, 'a');
    definition.operations = {
        {"calculate",
         {"test.input", 1, execution_contract::PayloadEncoding::kJson},
         {"test.output", 1, execution_contract::PayloadEncoding::kProtobuf},
         PluginOperationKind::kWorkflow,
         PluginOperationVisibility::kPublic},
        {"solve",
         {"test.section", 1, execution_contract::PayloadEncoding::kProtobuf},
         {"test.result", 1, execution_contract::PayloadEncoding::kProtobuf},
         PluginOperationKind::kCompute,
         PluginOperationVisibility::kInternal}
    };
    advertisement.enabledOperations = {{"calculate", 1024, 2048}};
    return advertisement;
}

std::string Scope()
{
    return GenerateUuidV4();
}

TEST(ExecutionV5CodecTest, ProgressKeepsScopeRevisionAndRejectsUnboundedOrMissingStage)
{
    execution_contract::ExecutionState state{
        Scope(),
        execution_contract::ExecutionPhase::kAccepted,
        {},
        {},
        execution_contract::ExecutionProgress{"Calculating", 2, 3, 17}
    };
    execution::v5::ExecutionState wire;
    protocol::v5::WriteExecutionState(state, &wire);
    const auto decoded = protocol::v5::ReadExecutionState(wire);
    ASSERT_TRUE(decoded);
    if (!decoded || !decoded->progress) {
        FAIL() << "进度快照未保留";
        return;
    }
    EXPECT_EQ(decoded->progress->revision, 17U);
    EXPECT_EQ(decoded->progress->completed, 2U);
    wire.set_progress_stage("");
    EXPECT_FALSE(protocol::v5::ReadExecutionState(wire));
    wire.set_progress_stage(std::string(129, 'x'));
    EXPECT_FALSE(protocol::v5::ReadExecutionState(wire));
}
TEST(ExecutionV5CodecTest, ReleaseDefinitionSurvivesDifferentEnabledSubsets)
{
    auto first = Advertisement();
    auto second = first;
    second.enabledOperations = {{"solve", 2048, 4096}};
    EXPECT_TRUE(IsSamePluginDefinition(first.definition, second.definition));
    std::string error;
    common::v5::PluginAdvertisement encoded;
    protocol::v5::WriteAdvertisement(second, &encoded);
    const auto decoded = protocol::v5::ReadAdvertisement(encoded, error);
    ASSERT_TRUE(decoded) << error;
    if (!decoded) {
        return;
    }
    EXPECT_EQ(decoded->definition, first.definition);
    ASSERT_EQ(decoded->enabledOperations.size(), 1U);
    EXPECT_EQ(decoded->enabledOperations.front().operation, "solve");
    PluginSelection selected{
        first.definition.pluginId, first.definition.version, first.definition.packageDigest, "calculate",
        first.definition.operations[0].input
    };
    EXPECT_TRUE(MatchesPluginAdvertisement(first, selected, 1024, 2048));
    EXPECT_FALSE(MatchesPluginAdvertisement(second, selected, 1024, 2048));
    EXPECT_FALSE(MatchesPluginAdvertisement(first, selected, 1025, 2048));
}

TEST(ExecutionV5CodecTest, RejectsUnknownMetadataAndInvalidInstanceSubset)
{
    auto advertisement = Advertisement();
    common::v5::PluginAdvertisement encoded;
    protocol::v5::WriteAdvertisement(advertisement, &encoded);
    std::string error;
    encoded.mutable_definition()->mutable_operations(0)->set_kind(common::v5::PluginOperation::KIND_UNSPECIFIED);
    EXPECT_FALSE(protocol::v5::ReadAdvertisement(encoded, error));
    protocol::v5::WriteAdvertisement(advertisement, &encoded);
    encoded.mutable_enabled_operations(0)->set_operation("unknown");
    EXPECT_FALSE(protocol::v5::ReadAdvertisement(encoded, error));
    protocol::v5::WriteAdvertisement(advertisement, &encoded);
    *encoded.add_enabled_operations() = encoded.enabled_operations(0);
    EXPECT_FALSE(protocol::v5::ReadAdvertisement(encoded, error));
    protocol::v5::WriteAdvertisement(advertisement, &encoded);
    encoded.mutable_enabled_operations(0)->set_max_input_bytes(0);
    EXPECT_FALSE(protocol::v5::ReadAdvertisement(encoded, error));
}

TEST(ExecutionV5CodecTest, TaskAndChildIdentityRoundTripRejectsPartialBinding)
{
    const auto definition = Advertisement().definition;
    execution_contract::ExecutionInvocation invocation;
    invocation.target = {definition.pluginId, definition.version, definition.packageDigest};
    invocation.request = {"request", "calculate", {"test.input", 1, execution_contract::PayloadEncoding::kJson, "{}"}};
    invocation.request.taskId = Scope();
    invocation.request.rootTaskId = Scope();
    invocation.expectedPluginInstanceId = Scope();
    invocation.expectedControlInstanceId = Scope();
    invocation.expectedNodeInstanceId = Scope();
    execution::v5::ExecuteRequest encoded;
    protocol::v5::WriteInvocation(invocation, invocation.expectedNodeInstanceId, &encoded);
    std::string error;
    const auto decoded = protocol::v5::ReadInvocation(encoded, 1024, error);
    ASSERT_TRUE(decoded) << error;
    EXPECT_EQ(decoded->request.taskId, invocation.request.taskId);
    EXPECT_EQ(decoded->request.rootTaskId, invocation.request.rootTaskId);
    EXPECT_EQ(decoded->expectedControlInstanceId, invocation.expectedControlInstanceId);
    encoded.clear_expected_node_instance_id();
    EXPECT_FALSE(protocol::v5::ReadInvocation(encoded, 1024, error));
    protocol::v5::WriteInvocation(invocation, invocation.expectedNodeInstanceId, &encoded);
    encoded.set_protocol_version(4);
    EXPECT_FALSE(protocol::v5::ReadInvocation(encoded, 1024, error));
    invocation.request.taskId.reset();
    invocation.callerTaskId = Scope();
    invocation.requesterInstanceId = Scope();
    task::v5::InvokeChildRequest child;
    protocol::v5::WriteChildInvocation(invocation, invocation.expectedNodeInstanceId, &child);
    const auto decodedChild = protocol::v5::ReadChildInvocation(child, 1024, error);
    ASSERT_TRUE(decodedChild) << error;
    EXPECT_EQ(decodedChild->callerTaskId, invocation.callerTaskId);
    EXPECT_FALSE(decodedChild->request.taskId);
    child.set_caller_task_id("invalid");
    EXPECT_FALSE(protocol::v5::ReadChildInvocation(child, 1024, error));
}

TEST(ExecutionV5CodecTest, DataReferenceChargesRealBytesAndIsMutuallyExclusiveWithInline)
{
    const data::DataReference reference{
        GenerateUuidV4(),
        GenerateUuidV4(),
        GenerateUuidV4(),
        "test.input",
        1,
        execution_contract::PayloadEncoding::kJson,
        data::kInlineBytes + 7,
        std::string(64, 'a')
    };
    const execution_contract::ExecutionPayload payload{
        "test.input", 1, execution_contract::PayloadEncoding::kJson, reference
    };
    execution::v5::ExecutionPayload wire;
    protocol::v5::WritePayload(payload, &wire);
    EXPECT_TRUE(wire.has_data_ref());
    EXPECT_FALSE(wire.has_data());
    std::string error;
    EXPECT_FALSE(protocol::v5::ReadPayload(wire, data::kInlineBytes, error));
    const auto decoded = protocol::v5::ReadPayload(wire, reference.length, error);
    ASSERT_TRUE(decoded) << error;
    if (!decoded) {
        return;
    }
    EXPECT_EQ(decoded->ByteSize(), reference.length);
    EXPECT_FALSE(decoded->IsInline());
    wire.mutable_data_ref()->set_schema_version(2);
    EXPECT_FALSE(protocol::v5::ReadPayload(wire, reference.length, error));
    protocol::v5::WritePayload(payload, &wire);
    wire.mutable_data_ref()->set_sha256("不完整摘要");
    EXPECT_FALSE(protocol::v5::ReadPayload(wire, reference.length, error));
    wire.set_data("abc");
    EXPECT_FALSE(wire.has_data_ref());
    EXPECT_TRUE(wire.has_data());
    const auto inlined = protocol::v5::ReadPayload(wire, 3, error);
    ASSERT_TRUE(inlined);
    if (!inlined) {
        return;
    }
    EXPECT_EQ(inlined->InlineData(), "abc");
}

}  // namespace
}  // namespace dcp
