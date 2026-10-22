#include <cstddef>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "contracts/PluginVersion.h"

namespace dcp {
namespace {
TEST(PluginVersionTest, AcceptsShorthandPrefixesAndIdentifierForms)
{
    for (const auto* version :
         {"0", "1", "1.0", "1.0.0", "v1", "V1.2.3", "1-0", "1-alpha-1.9", "1-Alpha.beta", "1+001", "1+build.001",
          "1.2.3-rc.1+build-7"}) {
        SCOPED_TRACE(version);
        EXPECT_TRUE(IsValidPluginVersion(version));
    }
}

TEST(PluginVersionTest, RejectsMalformedCorePrereleaseAndBuildIdentifiers)
{
    for (const auto* version :
         {"",           "v",        "V",          "01",           "1.01",     "1.0.00",    ".1",         "1.",
          "1..0",       "1.2.3.4",  "1-",         "1+",           "1-+build", "1-alpha.",  "1-alpha..1", "1-01",
          "1-alpha.01", "1+build.", "1+build..1", "1+build+more", "1_rc1",    "1-alpha_1", "1+build/1",  "1-测试",
          " 1",         "1 ",       "1\n",        "vv1",          "1.-1"}) {
        SCOPED_TRACE(version);
        EXPECT_FALSE(IsValidPluginVersion(version));
    }
}

TEST(PluginVersionTest, EnforcesTheWholeVersionByteLimit)
{
    // 上限覆盖前缀和各类标记，期望独立固定为公开合同的 128 字节。
    EXPECT_EQ(kMaxPluginVersionBytes, 128U);
    const std::vector<std::string> boundaryVersions{
        std::string(128, '9'), "v" + std::string(127, '9'), "1-" + std::string(126, 'a'), "1+" + std::string(126, 'a')
    };
    for (const auto& version : boundaryVersions) {
        SCOPED_TRACE(version);
        ASSERT_EQ(version.size(), 128U);
        EXPECT_TRUE(IsValidPluginVersion(version));
        EXPECT_FALSE(IsValidPluginVersion(version + "1"));
    }
}

TEST(PluginVersionTest, ShorthandPrefixesAndBuildMetadataDoNotChangePrecedence)
{
    const std::vector<std::pair<std::string_view, std::string_view>> equivalents{
        {"1", "1.0"},        {"1.0", "1.0.0"},
        {"v1", "V1.0.0"},    {"1.0.0+build.1", "1.0.0+build.2"},
        {"1+001", "V1.0.0"}, {"v1-alpha.1+build", "1.0.0-alpha.1+other"}
    };
    for (const auto& [left, right] : equivalents) {
        SCOPED_TRACE(std::string(left) + " == " + std::string(right));
        ASSERT_TRUE(IsValidPluginVersion(left));
        ASSERT_TRUE(IsValidPluginVersion(right));
        EXPECT_EQ(ComparePluginVersions(left, right), 0);
        EXPECT_EQ(ComparePluginVersions(right, left), 0);
    }
}

TEST(PluginVersionTest, OrdersPrereleaseIdentifiersAndReleaseCoreNumerically)
{
    // 明确列出发布顺序：数字按数值排在字母前，短预发布前缀排在其扩展前。
    const std::vector<std::string_view> ordered{
        "1.0.0-alpha", "1.0.0-alpha.1", "1.0.0-alpha.9", "1.0.0-alpha.10", "1.0.0-alpha.beta",
        "1.0.0-beta",  "1.0.0-beta.2",  "1.0.0-beta.11", "1.0.0-rc.1",     "1.0.0",
        "1.0.1",       "1.1",           "1.9",           "1.10",           "2"
    };
    for (const auto version : ordered) {
        ASSERT_TRUE(IsValidPluginVersion(version)) << version;
    }
    for (std::size_t lower = 0; lower < ordered.size(); ++lower) {
        for (std::size_t higher = lower + 1; higher < ordered.size(); ++higher) {
            SCOPED_TRACE(std::string(ordered[lower]) + " < " + std::string(ordered[higher]));
            EXPECT_LT(ComparePluginVersions(ordered[lower], ordered[higher]), 0);
            EXPECT_GT(ComparePluginVersions(ordered[higher], ordered[lower]), 0);
        }
    }
    EXPECT_LT(ComparePluginVersions("1-Alpha", "1-alpha"), 0);
    EXPECT_LT(ComparePluginVersions("1-9", "1-A"), 0);
}

TEST(PluginVersionTest, ComparesNumbersBeyondFixedWidthIntegers)
{
    const std::vector<std::pair<std::string_view, std::string_view>> increasing{
        {"18446744073709551615", "18446744073709551616"},
        {"1.18446744073709551615", "1.18446744073709551616"},
        {"1.0.18446744073709551615", "1.0.18446744073709551616"},
        {"1-18446744073709551615", "1-18446744073709551616"},
        {"9999999999999999999999999999999999999999", "10000000000000000000000000000000000000000"},
        {"1-9999999999999999999999999999999999999999", "1-10000000000000000000000000000000000000000"}
    };
    for (const auto& [left, right] : increasing) {
        SCOPED_TRACE(std::string(left) + " < " + std::string(right));
        ASSERT_TRUE(IsValidPluginVersion(left));
        ASSERT_TRUE(IsValidPluginVersion(right));
        EXPECT_LT(ComparePluginVersions(left, right), 0);
        EXPECT_GT(ComparePluginVersions(right, left), 0);
    }
}

TEST(PluginVersionTest, ValidVersionComparisonIsAntisymmetricAndTransitive)
{
    const std::vector<std::string_view> versions{
        "0",   "1-alpha", "1-alpha.9",    "1-alpha.10", "1-beta", "1-rc.1", "1",
        "1.0", "V1.0.0",  "v1.0.0+build", "1.0.1",      "1.10",   "2",      "18446744073709551616"
    };
    for (const auto version : versions) {
        ASSERT_TRUE(IsValidPluginVersion(version)) << version;
        EXPECT_EQ(ComparePluginVersions(version, version), 0);
    }
    for (const auto first : versions) {
        for (const auto second : versions) {
            SCOPED_TRACE(std::string(first) + " / " + std::string(second));
            const auto forward = ComparePluginVersions(first, second);
            const auto backward = ComparePluginVersions(second, first);
            EXPECT_EQ(forward < 0, backward > 0);
            EXPECT_EQ(forward == 0, backward == 0);
            for (const auto third : versions) {
                const auto following = ComparePluginVersions(second, third);
                if (forward <= 0 && following <= 0) {
                    EXPECT_LE(ComparePluginVersions(first, third), 0) << third;
                }
                if (forward < 0 && following < 0) {
                    EXPECT_LT(ComparePluginVersions(first, third), 0) << third;
                }
            }
        }
    }
}

TEST(PluginVersionTest, OrderedContainerGroupsEquivalentVersions)
{
    std::set<std::string, PluginVersionLess> versions{"2.0", "1.0.0-alpha", "v1+one", "0.9"};
    EXPECT_FALSE(versions.insert("1.0.0+two").second);
    EXPECT_FALSE(versions.insert("V1.0").second);
    EXPECT_FALSE(versions.insert("1.0.0-alpha+build").second);
    const std::vector<std::string> expected{"0.9", "1.0.0-alpha", "v1+one", "2.0"};
    EXPECT_EQ(std::vector<std::string>(versions.begin(), versions.end()), expected);
    EXPECT_NE(versions.find("1.0.0"), versions.end());
    EXPECT_NE(versions.find("V1-alpha+other"), versions.end());
    EXPECT_EQ(versions.find("1.0.1"), versions.end());
}
}  // namespace
}  // namespace dcp
