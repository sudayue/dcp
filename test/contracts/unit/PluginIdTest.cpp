#include <stdexcept>

#include <gtest/gtest.h>

#include "contracts/BuiltinPlugins.h"
#include "contracts/PluginId.h"

namespace dcp {
namespace {
TEST(PluginIdTest, OwnsCanonicalIdentityAndRejectsInvalidInput)
{
    EXPECT_EQ(PluginId("dcp.acoustic").Value(), "dcp.acoustic");
    EXPECT_THROW(PluginId("Upper"), std::invalid_argument);
    EXPECT_FALSE(PluginId::Parse(""));
    EXPECT_FALSE(PluginId::Parse("../escape"));
    EXPECT_FALSE(PluginId::Parse(std::string(129, 'a')));
    EXPECT_EQ(builtin::FindPlugin("acoustic"), builtin::kAcoustic);
    EXPECT_FALSE(builtin::FindPlugin("unknown"));
}

TEST(PluginIdTest, ModelCombinationIsNormalizedAndTypesRemainDistinct)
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
    EXPECT_EQ(first->Value(), "model.propogation.1");
    EXPECT_FALSE(MakeModelPluginId("../type", "1"));
    EXPECT_FALSE(MakeModelPluginId("TYPE", "0"));
    EXPECT_FALSE(MakeModelPluginId("TYPE", "-1"));
    EXPECT_FALSE(MakeModelPluginId("TYPE", "1.0"));
}
}  // namespace
}  // namespace dcp
