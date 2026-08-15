/**
 * @file PluginIdentityTest.cpp
 * @brief Plugin 复合逻辑身份与派生路径测试
 */

#include <cstdint>
#include <filesystem>
#include <stdexcept>
#include <string>

#include <gtest/gtest.h>

#include "common/Plugin/PluginIdentity.h"

namespace dcp {
namespace {

TEST(PluginIdentityTest, ValidatesSubtypeSyntax)
{
    EXPECT_TRUE(IsValidPluginSubtype(""));
    EXPECT_TRUE(IsValidPluginSubtype("acoustic"));
    EXPECT_TRUE(IsValidPluginSubtype("route_v2-test"));
    EXPECT_TRUE(IsValidPluginSubtype(std::string(64, 'a')));

    EXPECT_FALSE(IsValidPluginSubtype("Acoustic"));
    EXPECT_FALSE(IsValidPluginSubtype("_acoustic"));
    EXPECT_FALSE(IsValidPluginSubtype("-acoustic"));
    EXPECT_FALSE(IsValidPluginSubtype("acoustic/path"));
    EXPECT_FALSE(IsValidPluginSubtype("acoustic\\path"));
    EXPECT_FALSE(IsValidPluginSubtype("acoustic.path"));
    EXPECT_FALSE(IsValidPluginSubtype("acoustic%2fpath"));
    EXPECT_FALSE(IsValidPluginSubtype("acoustic path"));
    EXPECT_FALSE(IsValidPluginSubtype("声场"));
    EXPECT_FALSE(IsValidPluginSubtype(std::string(65, 'a')));
}

TEST(PluginIdentityTest, BuildsRouteKeyFromCanonicalIdentity)
{
    EXPECT_EQ("model/acoustic/12", MakeRouteKey({PluginType::kModel, "acoustic", 12}));
    EXPECT_EQ("model/route/12", MakeRouteKey({PluginType::kModel, "route", 12}));
    EXPECT_EQ("host/12", MakeRouteKey({PluginType::kHost, "", 12}));
}

TEST(PluginIdentityTest, BuildsCompositeDeploymentPath)
{
    EXPECT_EQ(std::filesystem::path("plugins/model/acoustic/12"),
              MakePluginRelativePath({PluginType::kModel, "acoustic", 12}));
    EXPECT_EQ(std::filesystem::path("plugins/host/12"), MakePluginRelativePath({PluginType::kHost, "", 12}));
}

TEST(PluginIdentityTest, RejectsInvalidIdentityBeforeBuildingDerivedKeys)
{
    EXPECT_THROW(MakeRouteKey({PluginType::kModel, "invalid/path", 12}), std::invalid_argument);
    EXPECT_THROW(MakeRouteKey({PluginType::kModel, "acoustic", 0}), std::invalid_argument);
    EXPECT_THROW(MakeRouteKey({static_cast<PluginType>(99), "", 12}), std::invalid_argument);
    EXPECT_THROW(MakePluginRelativePath({PluginType::kHost, "Host", 12}), std::invalid_argument);
}

TEST(PluginIdentityTest, ProvidesStableOrderingAndEquality)
{
    const PluginKey acoustic{PluginType::kModel, "acoustic", 12};
    const PluginKey acousticCopy{PluginType::kModel, "acoustic", 12};
    const PluginKey route{PluginType::kModel, "route", 12};
    const PluginKey host{PluginType::kHost, "", 12};

    EXPECT_EQ(acoustic, acousticCopy);
    EXPECT_NE(acoustic, route);
    EXPECT_LT(acoustic, route);
    EXPECT_LT(route, host);
}

}  // namespace
}  // namespace dcp
