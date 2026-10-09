/**
 * @file UuidTest.cpp
 * @brief 进程实例 UUID 校验测试
 */

#include <string>

#include <gtest/gtest.h>

#include "infra/identity/Uuid.h"

namespace dcp {
namespace {

TEST(UuidTest, GeneratedUuidIsCanonicalVersionFour)
{
    EXPECT_TRUE(IsValidUuid(GenerateUuidV4()));
}

TEST(UuidTest, RejectsNonCanonicalOrNonVersionFourUuid)
{
    EXPECT_TRUE(IsValidUuid("123e4567-e89b-42d3-a456-426614174000"));
    EXPECT_FALSE(IsValidUuid("123e4567-e89b-12d3-a456-426614174000"));
    EXPECT_FALSE(IsValidUuid("123E4567-E89B-42D3-A456-426614174000"));
    EXPECT_FALSE(IsValidUuid("123e4567e89b42d3a456426614174000"));
    EXPECT_FALSE(IsValidUuid(""));
}

}  // namespace
}  // namespace dcp
