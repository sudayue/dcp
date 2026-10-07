#include <string>

#include <gtest/gtest.h>

#include "Identity/Uuid.h"
#include "common/Protocol/ExecutionV4Codec.h"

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

execution_contract::TaskScope Scope()
{
    execution_contract::TaskScope scope;
    scope.rootTaskId = GenerateUuidV4();
    scope.taskId = scope.rootTaskId;
    scope.scopeId = GenerateUuidV4();
    scope.controlInstanceId = GenerateUuidV4();
    scope.nodeInstanceId = GenerateUuidV4();
    scope.pluginInstanceId = GenerateUuidV4();
    scope.kind = PluginOperationKind::kWorkflow;
    return scope;
}

TEST(ExecutionV4CodecTest, ReleaseDefinitionSurvivesDifferentEnabledSubsets)
{
    auto first = Advertisement();
    auto second = first;
    second.enabledOperations = {{"solve", 2048, 4096}};
    EXPECT_TRUE(IsSamePluginDefinition(first.definition, second.definition));
    std::string error;
    common::v4::PluginAdvertisement encoded;
    protocol::v4::WriteAdvertisement(second, &encoded);
    const auto decoded = protocol::v4::ReadAdvertisement(encoded, error);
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

TEST(ExecutionV4CodecTest, RejectsUnknownMetadataAndInvalidInstanceSubset)
{
    auto advertisement = Advertisement();
    common::v4::PluginAdvertisement encoded;
    protocol::v4::WriteAdvertisement(advertisement, &encoded);
    std::string error;
    encoded.mutable_definition()->mutable_operations(0)->set_kind(common::v4::PluginOperation::KIND_UNSPECIFIED);
    EXPECT_FALSE(protocol::v4::ReadAdvertisement(encoded, error));
    protocol::v4::WriteAdvertisement(advertisement, &encoded);
    encoded.mutable_enabled_operations(0)->set_operation("unknown");
    EXPECT_FALSE(protocol::v4::ReadAdvertisement(encoded, error));
    protocol::v4::WriteAdvertisement(advertisement, &encoded);
    *encoded.add_enabled_operations() = encoded.enabled_operations(0);
    EXPECT_FALSE(protocol::v4::ReadAdvertisement(encoded, error));
    protocol::v4::WriteAdvertisement(advertisement, &encoded);
    encoded.mutable_enabled_operations(0)->set_max_input_bytes(0);
    EXPECT_FALSE(protocol::v4::ReadAdvertisement(encoded, error));
}

TEST(ExecutionV4CodecTest, ScopeRoundTripAndParentShapeValidation)
{
    const auto advertisement = Advertisement();
    const auto& definition = advertisement.definition;
    execution_contract::ExecutionInvocation invocation;
    invocation.target = {definition.pluginId, definition.version, definition.packageDigest};
    invocation.request = {"request", "calculate", {"test.input", 1, execution_contract::PayloadEncoding::kJson, "{}"}};
    invocation.request.scope = Scope();
    invocation.callerScope = invocation.request.scope;
    execution::v4::ExecuteRequest encoded;
    protocol::v4::WriteInvocation(invocation, invocation.request.scope->pluginInstanceId, &encoded);
    std::string error;
    const auto decoded = protocol::v4::ReadInvocation(encoded, 1024, error);
    ASSERT_TRUE(decoded) << error;
    if (!decoded) {
        return;
    }
    ASSERT_TRUE(decoded->request.scope);
    ASSERT_TRUE(decoded->callerScope);
    if (!decoded->request.scope || !decoded->callerScope) {
        return;
    }
    EXPECT_EQ(decoded->request.scope->scopeId, invocation.request.scope->scopeId);
    EXPECT_EQ(decoded->callerScope->pluginInstanceId, invocation.callerScope->pluginInstanceId);
    encoded.mutable_scope()->set_parent_task_id(GenerateUuidV4());
    EXPECT_FALSE(protocol::v4::ReadInvocation(encoded, 1024, error));
    protocol::v4::WriteInvocation(invocation, invocation.request.scope->pluginInstanceId, &encoded);
    encoded.mutable_caller_scope()->set_kind(common::v4::PluginOperation::COMPUTE);
    EXPECT_FALSE(protocol::v4::ReadInvocation(encoded, 1024, error));
    protocol::v4::WriteInvocation(invocation, invocation.request.scope->pluginInstanceId, &encoded);
    encoded.set_protocol_version(3);
    EXPECT_FALSE(protocol::v4::ReadInvocation(encoded, 1024, error));
}

}  // namespace
}  // namespace dcp
