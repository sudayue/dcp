#include <string>
#include <string_view>
#include <vector>

#include <gtest/gtest.h>

#include "common/Plugin/PluginDescriptor.h"

namespace dcp {
namespace {

PluginDescriptor MakeDescriptor()
{
    PluginDescriptor descriptor;
    descriptor.pluginId = "model.fast_tl";
    descriptor.displayName = "外部声场模型";
    descriptor.source = PluginSource::kExternal;
    descriptor.adapter = "model";
    descriptor.version = "1.5";
    descriptor.packageDigest = std::string(64, 'a');
    descriptor.operations = {{"model.invoke",
                              {"model.json", 1, execution_contract::PayloadEncoding::kJson},
                              {"model.json", 1, execution_contract::PayloadEncoding::kJson}}};
    return descriptor;
}

TEST(PluginDescriptorTest, PluginIdRejectsPathAmbiguityAndInvalidBytes)
{
    for (const std::string& id :
         {std::string("dcp.acoustic_tl"), std::string("a"), std::string(128, 'a'), std::string("model.fast-tl_2")}) {
        EXPECT_TRUE(IsValidPluginId(id)) << id;
    }
    for (const std::string& id : {std::string(), std::string("Model.tl"), std::string("2model"), std::string("model/3"),
                                  std::string("../model"), std::string("model%2ftl"), std::string("model tl"),
                                  std::string("模型"), std::string("model\0tl", 8), std::string(129, 'a')}) {
        EXPECT_FALSE(IsValidPluginId(id));
    }
}

TEST(PluginDescriptorTest, DigestHasOneCanonicalSha256Representation)
{
    EXPECT_TRUE(IsValidPackageDigest(std::string(64, 'a')));
    EXPECT_TRUE(IsValidPackageDigest(std::string(64, '0')));
    for (const auto& digest :
         {std::string(), std::string(63, 'a'), std::string(65, 'a'), std::string(64, 'A'), std::string(64, 'g')}) {
        EXPECT_FALSE(IsValidPackageDigest(digest));
    }
}

TEST(PluginDescriptorTest, ValidatesSourceContractsAndCapacityAtTheBoundary)
{
    auto descriptor = MakeDescriptor();
    EXPECT_FALSE(ValidatePluginDescriptor(descriptor).has_value());
    descriptor.limits.maxQueued = 0;
    EXPECT_FALSE(ValidatePluginDescriptor(descriptor).has_value());
    descriptor.operations.push_back(descriptor.operations.front());
    EXPECT_TRUE(ValidatePluginDescriptor(descriptor).has_value());
    descriptor.operations.pop_back();
    descriptor.operations.front().input.version = 0;
    EXPECT_TRUE(ValidatePluginDescriptor(descriptor).has_value());
    descriptor.operations.front().input.version = 1;
    // scoped enum 的固定 int 底层允许此转换；仅构造未知输入验证边界拒绝。
    // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange)
    descriptor.operations.front().output.encoding = static_cast<execution_contract::PayloadEncoding>(77);
    EXPECT_TRUE(ValidatePluginDescriptor(descriptor).has_value());
    descriptor.operations.front().output.encoding = execution_contract::PayloadEncoding::kJson;
    descriptor.limits.maxRunning = 0;
    EXPECT_TRUE(ValidatePluginDescriptor(descriptor).has_value());
    descriptor.limits.maxRunning = 1;
    // 同上，此值不会作为有效发布身份进入执行路径。
    // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange)
    descriptor.source = static_cast<PluginSource>(77);
    EXPECT_TRUE(ValidatePluginDescriptor(descriptor).has_value());
}

TEST(PluginDescriptorTest, SelectsOnlyExactReleaseAndSupportedSchema)
{
    const auto descriptor = MakeDescriptor();
    PluginSelection selection{descriptor.pluginId,
                              descriptor.version,
                              descriptor.packageDigest,
                              "model.invoke",
                              {"model.json", 1, execution_contract::PayloadEncoding::kJson}};
    EXPECT_TRUE(MatchesPlugin(descriptor, selection));
    selection.version = "2.0";
    EXPECT_FALSE(MatchesPlugin(descriptor, selection));
    selection.version = descriptor.version;
    selection.packageDigest = std::string(64, 'b');
    EXPECT_FALSE(MatchesPlugin(descriptor, selection));
    selection.packageDigest = descriptor.packageDigest;
    selection.operation = "acoustic.tl.section";
    EXPECT_FALSE(MatchesPlugin(descriptor, selection));
    selection.operation = "model.invoke";
    selection.input.encoding = execution_contract::PayloadEncoding::kProtobuf;
    EXPECT_FALSE(MatchesPlugin(descriptor, selection));
    selection.input.encoding = execution_contract::PayloadEncoding::kJson;
    selection.input.version = 2;
    EXPECT_FALSE(MatchesPlugin(descriptor, selection));
}

TEST(PluginDescriptorTest, ContentAndCapacityChangesAreObservableDuringRegistration)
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
    changed.packageDigest = std::string(64, 'b');
    EXPECT_NE(changed, descriptor);
}

}  // namespace
}  // namespace dcp
