/**
 * @file JsonObjectTextTest.cpp
 * @brief 零建树 JSON object 文本校验测试
 */

#include <string>

#include <gtest/gtest.h>

#include "infra/json/JsonObjectText.h"

namespace dcp {
namespace {

TEST(JsonObjectTextTest, AcceptsValidObjects)
{
    EXPECT_TRUE(common::IsJsonObjectText("{}"));
    EXPECT_TRUE(common::IsJsonObjectText(R"({"a":1})"));
    EXPECT_TRUE(common::IsJsonObjectText(R"({"a":{"b":[1,2,3]},"c":"x"})"));
    EXPECT_TRUE(common::IsJsonObjectText("  {\"a\":1}\r\n"));
}

TEST(JsonObjectTextTest, RejectsNonObjectTopLevel)
{
    EXPECT_FALSE(common::IsJsonObjectText(R"([1,2,3])"));
    EXPECT_FALSE(common::IsJsonObjectText("[]"));
    EXPECT_FALSE(common::IsJsonObjectText("42"));
    EXPECT_FALSE(common::IsJsonObjectText(R"("str")"));
    EXPECT_FALSE(common::IsJsonObjectText("true"));
    EXPECT_FALSE(common::IsJsonObjectText("null"));
}

TEST(JsonObjectTextTest, RejectsEmptyAndMalformed)
{
    EXPECT_FALSE(common::IsJsonObjectText(""));
    EXPECT_FALSE(common::IsJsonObjectText("   "));
    EXPECT_FALSE(common::IsJsonObjectText(R"({"a":1)"));
    EXPECT_FALSE(common::IsJsonObjectText(R"({"a":})"));
    EXPECT_FALSE(common::IsJsonObjectText(R"({a:1})"));
}

TEST(JsonObjectTextTest, RejectsTrailingGarbage)
{
    // accept 为严格模式：合法 object 之后的尾部内容必须被拒，等价于原 parse+is_object 判定
    EXPECT_FALSE(common::IsJsonObjectText(R"({"a":1}extra)"));
    EXPECT_FALSE(common::IsJsonObjectText(R"({"a":1}{"b":2})"));
    EXPECT_FALSE(common::IsJsonObjectText(R"({"a":1}})"));
}

TEST(JsonObjectTextTest, AcceptsLargeObject)
{
    std::string large = R"({"grid":[)";
    for (int i = 0; i < 10000; ++i) {
        if (i > 0) {
            large += ',';
        }
        large += R"({"idx":)" + std::to_string(i) + R"(,"v":[1.0,2.0,3.0]})";
    }
    large += "]}";
    EXPECT_TRUE(common::IsJsonObjectText(large));
}

}  // namespace
}  // namespace dcp
