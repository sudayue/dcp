/**
 * @file ProtocolValidationTest.cpp
 * @brief 公共协议字段校验测试
 */

#include <string>

#include <gtest/gtest.h>

#include "Protocol/ProtocolValidation.h"
#include "Identity/Uuid.h"

namespace dcp {
namespace {

TEST(ProtocolValidationTest, AcceptsCanonicalRouteKeys)
{
    EXPECT_TRUE(IsValidRouteKey("a"));
    EXPECT_TRUE(IsValidRouteKey("model/0"));
    EXPECT_TRUE(IsValidRouteKey("route_planner"));
    EXPECT_TRUE(IsValidRouteKey("segment-a/segment_b"));
    EXPECT_TRUE(IsValidRouteKey(std::string(64, 'a') + "/" + std::string(63, 'b')));
}

TEST(ProtocolValidationTest, RejectsNonCanonicalRouteKeys)
{
    EXPECT_FALSE(IsValidRouteKey(""));
    EXPECT_FALSE(IsValidRouteKey("Model/0"));
    EXPECT_FALSE(IsValidRouteKey("model.0"));
    EXPECT_FALSE(IsValidRouteKey("model//0"));
    EXPECT_FALSE(IsValidRouteKey("/model/0"));
    EXPECT_FALSE(IsValidRouteKey("model/0/"));
    EXPECT_FALSE(IsValidRouteKey("model/../0"));
    EXPECT_FALSE(IsValidRouteKey(std::string(65, 'a')));
    EXPECT_FALSE(IsValidRouteKey(std::string(129, 'a')));
}

TEST(ProtocolValidationTest, GeneratedUuidIsCanonicalVersionFour)
{
    EXPECT_TRUE(IsValidUuid(GenerateUuidV4()));
}

TEST(ProtocolValidationTest, RejectsNonCanonicalOrNonVersionFourUuid)
{
    EXPECT_TRUE(IsValidUuid("123e4567-e89b-42d3-a456-426614174000"));
    EXPECT_FALSE(IsValidUuid("123e4567-e89b-12d3-a456-426614174000"));
    EXPECT_FALSE(IsValidUuid("123E4567-E89B-42D3-A456-426614174000"));
    EXPECT_FALSE(IsValidUuid("123e4567e89b42d3a456426614174000"));
    EXPECT_FALSE(IsValidUuid(""));
}

}  // namespace
}  // namespace dcp
