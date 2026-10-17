#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <gtest/gtest.h>

#include "contracts/PluginContract.h"
#include "contracts/ValueFormat.h"
#include "support/PluginAdvertisementTestSupport.h"

namespace dcp {
namespace {
TEST(PluginContractTest, BinaryIsAnExplicitSupportedPayloadEncoding)
{
    EXPECT_FALSE(ValidatePayloadEncoding(PayloadEncoding::kBinary));
    const PluginOperation operation{
        "calculate", PayloadEncoding::kJson, PayloadEncoding::kBinary, PluginOperationKind::kCompute,
        PluginOperationVisibility::kPublic
    };
    EXPECT_FALSE(ValidatePluginOperation(operation));
}

TEST(PluginContractTest, ReleaseAndSelectionUseCanonicalIdentity)
{
    const PluginRelease release{"test.plugin", "1.0"};
    EXPECT_FALSE(ValidatePluginRelease(release));
    const PluginSelection selected{release, "solve"};
    auto changed = selected;
    changed.release.version += "+other";
    EXPECT_NE(changed, selected);
    changed = selected;
    changed.operation = "other";
    EXPECT_NE(changed, selected);
}

PluginDefinition MakeDescriptor()
{
    PluginDefinition descriptor;
    descriptor.release.pluginId = "model.fast_tl";
    descriptor.displayName = "外部声场模型";
    descriptor.release.version = "1.5";
    descriptor.operations = {{"model.invoke", PayloadEncoding::kJson, PayloadEncoding::kJson}};
    return descriptor;
}

TEST(PluginContractTest, PluginIdRejectsPathAmbiguityAndInvalidBytes)
{
    for (const std::string& id :
         {std::string("dcp.acoustic_tl"), std::string("a"), std::string(128, 'a'), std::string("model.fast-tl_2")}) {
        EXPECT_TRUE(IsValidIdentifier(id)) << id;
    }
    for (const std::string& id :
         {std::string(), std::string("Model.tl"), std::string("2model"), std::string("model/3"),
          std::string("../model"), std::string("model%2ftl"), std::string("model tl"), std::string("模型"),
          std::string("model\0tl", 8), std::string(129, 'a')}) {
        EXPECT_FALSE(IsValidIdentifier(id));
    }
}

TEST(PluginContractTest, ValidatesDisplayContractsAndCapacityAtTheBoundary)
{
    auto descriptor = MakeDescriptor();
    EXPECT_FALSE(descriptor.Validate().has_value());
    descriptor.limits.maxQueued = 0;
    EXPECT_FALSE(descriptor.Validate().has_value());
    descriptor.operations.push_back(descriptor.operations.front());
    EXPECT_TRUE(descriptor.Validate().has_value());
    descriptor.operations.pop_back();
    descriptor.operations.front().inputEncoding = PayloadEncoding::kUnspecified;
    EXPECT_TRUE(descriptor.Validate().has_value());
    descriptor.operations.front().inputEncoding = PayloadEncoding::kJson;
    // scoped enum 的固定 int 底层允许此转换；仅构造未知输入验证边界拒绝。
    // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange)
    descriptor.operations.front().outputEncoding = static_cast<execution_contract::PayloadEncoding>(77);
    EXPECT_TRUE(descriptor.Validate().has_value());
    descriptor.operations.front().outputEncoding = execution_contract::PayloadEncoding::kJson;
    descriptor.limits.maxRunning = 0;
    EXPECT_TRUE(descriptor.Validate().has_value());
    descriptor.limits.maxRunning = 1;
    descriptor.displayName.clear();
    EXPECT_TRUE(descriptor.Validate().has_value());
}

TEST(PluginContractTest, SelectsOnlyExactReleaseAndSupportedOperation)
{
    const auto descriptor = MakeDescriptor();
    PluginSelection selection{{descriptor.release.pluginId, descriptor.release.version}, "model.invoke"};
    EXPECT_TRUE(descriptor.Matches(selection));
    selection.release.version = "2.0";
    EXPECT_FALSE(descriptor.Matches(selection));
    selection.release.version = descriptor.release.version;
    selection.operation = "acoustic.tl.section";
    EXPECT_FALSE(descriptor.Matches(selection));
    selection.operation = "model.invoke";
    EXPECT_TRUE(descriptor.Matches(selection));
}

TEST(PluginContractTest, InputSelectionPreservesTheInstancesFixedResultLimit)
{
    auto advertisement = test::AdvertisePublication(MakeDescriptor());
    auto& configured = advertisement.capabilities.enabledOperations.front();
    configured.maxInputSize = 16;
    configured.maxResultSize = 32;
    ASSERT_FALSE(advertisement.Validate());
    const PluginSelection selected{advertisement.definition.release, "model.invoke"};
    EXPECT_TRUE(advertisement.Supports(selected, 16));
    EXPECT_TRUE(advertisement.AllowsOperation("model.invoke", 16));
    EXPECT_FALSE(advertisement.Supports(selected, 17));
    EXPECT_FALSE(advertisement.AllowsOperation("model.invoke", 17));
    const auto* fixed = advertisement.capabilities.FindOperation("model.invoke");
    ASSERT_NE(fixed, nullptr);
    EXPECT_EQ(fixed, &configured);
    EXPECT_EQ(fixed->maxResultSize, 32U);
    EXPECT_EQ(advertisement.capabilities.FindOperation("missing"), nullptr);
}

TEST(PluginContractTest, AdmissionDistinguishesInputCapacityDisabledOperationAndRelease)
{
    auto definition = MakeDescriptor();
    definition.operations.push_back({"model.other", PayloadEncoding::kJson, PayloadEncoding::kJson});
    const std::vector<PluginOperationCapability> enabled{{"model.invoke", 16, 32}};
    PluginSelection selected{definition.release, "model.invoke"};
    EXPECT_TRUE(std::holds_alternative<const PluginOperation*>(definition.CheckCapabilities(enabled, selected, 16)));
    EXPECT_EQ(
        std::get<PluginCapabilityFailure>(definition.CheckCapabilities(enabled, selected, 17)),
        PluginCapabilityFailure::kInputTooLarge
    );
    selected.operation = "model.other";
    EXPECT_EQ(
        std::get<PluginCapabilityFailure>(definition.CheckCapabilities(enabled, selected, 1)),
        PluginCapabilityFailure::kOperationDisabled
    );
    selected.release.version = "2.0";
    EXPECT_EQ(
        std::get<PluginCapabilityFailure>(definition.CheckCapabilities(enabled, selected, 1)),
        PluginCapabilityFailure::kContractNotFound
    );
}

TEST(PluginContractTest, ContentAndCapacityChangesAreObservableDuringRegistration)
{
    const auto descriptor = MakeDescriptor();
    auto changed = descriptor;
    EXPECT_EQ(changed, descriptor);
    changed.limits.maxResultSize += 1;
    EXPECT_NE(changed, descriptor);
    changed = descriptor;
    changed.operations.front().outputEncoding = PayloadEncoding::kProtobuf;
    EXPECT_NE(changed, descriptor);
    changed = descriptor;
    changed.release.version += "+other";
    EXPECT_NE(changed, descriptor);
}

TEST(PluginContractTest, FullInstanceAdvertisementsIncludeMetadataAndOrderedCapabilities)
{
    auto definition = MakeDescriptor();
    definition.operations.push_back({"model.other", PayloadEncoding::kJson, PayloadEncoding::kJson});
    const PluginInstanceAdvertisement original{
        "instance", "127.0.0.1:20000", "原实例", dcp::test::AdvertisePublication(definition)
    };
    const std::vector<PluginInstanceAdvertisement> snapshot{original};
    auto updated = snapshot;
    EXPECT_EQ(updated, snapshot);
    EXPECT_FALSE(updated.front() != original);
    updated.front().instanceName = "更名实例";
    EXPECT_NE(updated, snapshot);
    EXPECT_TRUE(updated.front().advertisement.definition.HasSameReleaseContract(definition));
    updated = snapshot;
    updated.front().rpcEndpoint = "127.0.0.1:20001";
    EXPECT_NE(updated, snapshot);
    updated = snapshot;
    updated.front().instanceId = "replacement";
    EXPECT_NE(updated, snapshot);
    updated = snapshot;
    auto& capabilities = updated.front().advertisement.capabilities.enabledOperations;
    std::swap(capabilities.front(), capabilities.back());
    EXPECT_NE(updated, snapshot);
    updated = snapshot;
    ++updated.front().advertisement.capabilities.maxLiveSessions;
    EXPECT_NE(updated, snapshot);
    updated = snapshot;
    updated.front().advertisement.definition.operations.front().outputEncoding = PayloadEncoding::kProtobuf;
    EXPECT_NE(updated, snapshot);
}

TEST(PluginContractTest, FrozenSelectionIncludesOperationAndCompleteRelease)
{
    const PluginSelection selected{{"test.model", "1.0"}, "model.invoke"};
    auto changed = selected;
    EXPECT_EQ(changed, selected);
    changed.operation = "model.other";
    EXPECT_NE(changed, selected);
    changed = selected;
    changed.release.version = "2.0";
    EXPECT_NE(changed, selected);
    changed = selected;
    changed.release.version += "+other";
    EXPECT_NE(changed, selected);
    changed = selected;
    changed.release.pluginId = "other.model";
    EXPECT_NE(changed, selected);
}

}  // namespace
TEST(PluginContractTest, ModelCombinationIsNormalizedAndTypesRemainDistinct)
{
    const auto first = MakeModelPluginId("PROPOGATION", "001");
    const auto second = MakeModelPluginId("propogation", "1");
    const auto other = MakeModelPluginId("OTHER_TYPE", "1");
    if (!first) {
        FAIL() << "合法组合身份解析失败";
        return;
    }
    EXPECT_EQ(first, second);
    EXPECT_NE(first, other);
    EXPECT_EQ(first.value(), "model.propogation.1");
    EXPECT_FALSE(MakeModelPluginId("../type", "1"));
    EXPECT_FALSE(MakeModelPluginId("TYPE", "0"));
    EXPECT_FALSE(MakeModelPluginId("TYPE", "-1"));
    EXPECT_FALSE(MakeModelPluginId("TYPE", "1.0"));
}

}  // namespace dcp
