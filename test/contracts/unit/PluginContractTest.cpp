#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "contracts/PayloadContract.h"
#include "contracts/PluginContract.h"
#include "contracts/ValueFormat.h"
#include "support/PluginAdvertisementTestSupport.h"

namespace dcp {
namespace {
TEST(PluginContractTest, ReleaseAndSelectionUseCanonicalIdentity)
{
    const PluginRelease release{"test.plugin", "1.0", std::string(64, 'a')};
    EXPECT_FALSE(ValidatePluginRelease(release));
    const PluginSelection selected{release, "solve", {"test.input", 1}};
    auto changed = selected;
    changed.release.packageDigest = std::string(64, 'b');
    EXPECT_NE(changed, selected);
    changed = selected;
    changed.input.version = 2;
    EXPECT_NE(changed, selected);
}
TEST(PluginContractTest, ReferenceFormatDoesNotImposeStorageQuota)
{
    data::DataReference reference{
        "11111111-1111-4111-8111-111111111111",
        "22222222-2222-4222-8222-222222222222",
        "33333333-3333-4333-8333-333333333333",
        {"test.data", 1, execution_contract::PayloadEncoding::kProtobuf},
        1024ULL * 1024 * 1024 + 1,
        std::string(64, 'a')
    };
    EXPECT_FALSE(data::ValidateReference(reference));
    reference.schema.version = 0;
    EXPECT_TRUE(data::ValidateReference(reference));
}
}  // namespace
}  // namespace dcp

namespace dcp {
namespace {

PluginDefinition MakeDescriptor()
{
    PluginDefinition descriptor;
    descriptor.release.pluginId = "model.fast_tl";
    descriptor.displayName = "外部声场模型";
    descriptor.release.version = "1.5";
    descriptor.release.packageDigest = std::string(64, 'a');
    descriptor.operations = {
        {"model.invoke",
         {"model.json", 1, execution_contract::PayloadEncoding::kJson},
         {"model.json", 1, execution_contract::PayloadEncoding::kJson}}
    };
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

TEST(PluginContractTest, DigestHasOneCanonicalSha256Representation)
{
    EXPECT_TRUE(IsCanonicalSha256(std::string(64, 'a')));
    EXPECT_TRUE(IsCanonicalSha256(std::string(64, '0')));
    for (const auto& digest :
         {std::string(), std::string(63, 'a'), std::string(65, 'a'), std::string(64, 'A'), std::string(64, 'g')}) {
        EXPECT_FALSE(IsCanonicalSha256(digest));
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
    descriptor.operations.front().input.version = 0;
    EXPECT_TRUE(descriptor.Validate().has_value());
    descriptor.operations.front().input.version = 1;
    // scoped enum 的固定 int 底层允许此转换；仅构造未知输入验证边界拒绝。
    // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange)
    descriptor.operations.front().output.encoding = static_cast<execution_contract::PayloadEncoding>(77);
    EXPECT_TRUE(descriptor.Validate().has_value());
    descriptor.operations.front().output.encoding = execution_contract::PayloadEncoding::kJson;
    descriptor.limits.maxRunning = 0;
    EXPECT_TRUE(descriptor.Validate().has_value());
    descriptor.limits.maxRunning = 1;
    descriptor.displayName.clear();
    EXPECT_TRUE(descriptor.Validate().has_value());
}

TEST(PluginContractTest, SelectsOnlyExactReleaseAndSupportedSchema)
{
    const auto descriptor = MakeDescriptor();
    PluginSelection selection{
        {descriptor.release.pluginId, descriptor.release.version, descriptor.release.packageDigest},
        "model.invoke",
        {"model.json", 1, execution_contract::PayloadEncoding::kJson}
    };
    EXPECT_TRUE(descriptor.Matches(selection));
    selection.release.version = "2.0";
    EXPECT_FALSE(descriptor.Matches(selection));
    selection.release.version = descriptor.release.version;
    selection.release.packageDigest = std::string(64, 'b');
    EXPECT_FALSE(descriptor.Matches(selection));
    selection.release.packageDigest = descriptor.release.packageDigest;
    selection.operation = "acoustic.tl.section";
    EXPECT_FALSE(descriptor.Matches(selection));
    selection.operation = "model.invoke";
    selection.input.encoding = execution_contract::PayloadEncoding::kProtobuf;
    EXPECT_FALSE(descriptor.Matches(selection));
    selection.input.encoding = execution_contract::PayloadEncoding::kJson;
    selection.input.version = 2;
    EXPECT_FALSE(descriptor.Matches(selection));
}

TEST(PluginContractTest, ContentAndCapacityChangesAreObservableDuringRegistration)
{
    const auto descriptor = MakeDescriptor();
    auto changed = descriptor;
    EXPECT_EQ(changed, descriptor);
    changed.limits.maxResultBytes += 1;
    EXPECT_NE(changed, descriptor);
    changed = descriptor;
    changed.operations.front().output.id = "different.result";
    EXPECT_NE(changed, descriptor);
    changed = descriptor;
    changed.release.packageDigest = std::string(64, 'b');
    EXPECT_NE(changed, descriptor);
}

TEST(PluginContractTest, FullInstanceAdvertisementsIncludeMetadataAndOrderedCapabilities)
{
    auto definition = MakeDescriptor();
    definition.operations.push_back({"model.other", {"other.input", 1}, {"other.output", 1}});
    const PluginInstanceAdvertisement original{
        "instance", "127.0.0.1:20000", "原实例", dcp::test::AdvertisePublication(definition)
    };
    const std::vector<PluginInstanceAdvertisement> snapshot{original};
    auto updated = snapshot;
    EXPECT_EQ(updated, snapshot);
    EXPECT_FALSE(updated.front() != original);
    updated.front().instanceName = "更名实例";
    EXPECT_NE(updated, snapshot);
    EXPECT_TRUE(updated.front().advertisement.definition.HasSameDefinition(definition));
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
    ++updated.front().advertisement.definition.operations.front().output.version;
    EXPECT_NE(updated, snapshot);
}

TEST(PluginContractTest, FrozenSelectionIncludesOperationAndEveryInputSchemaField)
{
    const PluginSelection selected{{"test.model", "1.0", std::string(64, 'a')}, "model.invoke", {"input.json", 1}};
    auto changed = selected;
    EXPECT_EQ(changed, selected);
    changed.operation = "model.other";
    EXPECT_NE(changed, selected);
    changed = selected;
    changed.input.id = "other.input";
    EXPECT_NE(changed, selected);
    changed = selected;
    ++changed.input.version;
    EXPECT_NE(changed, selected);
    changed = selected;
    changed.input.encoding = execution_contract::PayloadEncoding::kProtobuf;
    EXPECT_NE(changed, selected);
    changed = selected;
    changed.release.version = "2.0";
    EXPECT_NE(changed, selected);
    changed = selected;
    changed.release.packageDigest.assign(64, 'b');
    EXPECT_NE(changed, selected);
    changed = selected;
    changed.release.pluginId = "other.model";
    EXPECT_NE(changed, selected);
}

}  // namespace
}  // namespace dcp
