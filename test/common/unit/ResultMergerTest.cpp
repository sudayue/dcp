/**
 * @file ResultMergerTest.cpp
 * @brief ResultMerger 单元测试
 *
 * 验证各 MergePolicy 的聚合行为：
 * - CONCAT: 字符串拼接
 * - JSON_ARRAY: JSON 数组包装
 * - JSON_MERGE: 深度合并 JSON 对象
 * - NONE: 不聚合
 */

#include <gtest/gtest.h>

#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "policy/MergePolicy.h"

namespace dcp {

// ==================== CONCAT 测试 ====================

TEST(ResultMergerTest, Concat_TwoShards) {
    std::vector<std::string> shards = {"aaa\n", "bbb\n"};
    std::string merged;
    EXPECT_TRUE(ResultMerger::Merge(MergePolicy::CONCAT, shards, merged));
    EXPECT_EQ(merged, "aaa\nbbb\n");
}

TEST(ResultMergerTest, Concat_ThreeShards) {
    std::vector<std::string> shards = {"row1\nrow2\n", "row3\nrow4\n", "row5\n"};
    std::string merged;
    EXPECT_TRUE(ResultMerger::Merge(MergePolicy::CONCAT, shards, merged));
    EXPECT_EQ(merged, "row1\nrow2\nrow3\nrow4\nrow5\n");
}

TEST(ResultMergerTest, Concat_PreservesOrder) {
    std::vector<std::string> shards = {"FIRST", "SECOND", "THIRD"};
    std::string merged;
    EXPECT_TRUE(ResultMerger::Merge(MergePolicy::CONCAT, shards, merged));
    EXPECT_EQ(merged, "FIRSTSECONDTHIRD");
}

TEST(ResultMergerTest, Concat_SingleShard) {
    std::vector<std::string> shards = {"only"};
    std::string merged;
    EXPECT_TRUE(ResultMerger::Merge(MergePolicy::CONCAT, shards, merged));
    EXPECT_EQ(merged, "only");
}

TEST(ResultMergerTest, Concat_TltTextSimulation) {
    // 模拟 bellhop _tlt.txt 两个分片（各 2 行，NRr=3）
    std::string shard1 = "10.5,11.2,12.0\n13.1,14.3,15.7\n";
    std::string shard2 = "20.0,21.5,22.3\n23.4,24.6,25.8\n";
    std::vector<std::string> shards = {shard1, shard2};
    std::string merged;
    EXPECT_TRUE(ResultMerger::Merge(MergePolicy::CONCAT, shards, merged));
    EXPECT_EQ(merged, shard1 + shard2);
    // 验证行数: 2+2=4 行
    int lines = 0;
    for (char c : merged) if (c == '\n') ++lines;
    EXPECT_EQ(lines, 4);
}

// ==================== JSON_ARRAY 测试 ====================

TEST(ResultMergerTest, JsonArray_TwoValidJsonShards) {
    std::vector<std::string> shards = {
        R"({"freq":100,"tl":50.0})",
        R"({"freq":200,"tl":60.0})"
    };
    std::string merged;
    EXPECT_TRUE(ResultMerger::Merge(MergePolicy::JSON_ARRAY, shards, merged));

    auto parsed = nlohmann::json::parse(merged);
    ASSERT_TRUE(parsed.is_array());
    ASSERT_EQ(parsed.size(), 2u);
    EXPECT_EQ(parsed[0]["freq"], 100);
    EXPECT_EQ(parsed[1]["freq"], 200);
}

TEST(ResultMergerTest, JsonArray_SkipsInvalidJson) {
    std::vector<std::string> shards = {
        R"({"valid":1})",
        "not-valid-json",
        R"({"valid":2})"
    };
    std::string merged;
    EXPECT_TRUE(ResultMerger::Merge(MergePolicy::JSON_ARRAY, shards, merged));

    auto parsed = nlohmann::json::parse(merged);
    ASSERT_TRUE(parsed.is_array());
    EXPECT_EQ(parsed.size(), 2u);  // 无效 JSON 被跳过
}

TEST(ResultMergerTest, JsonArray_AllInvalidJson_ReturnsEmptyArray) {
    std::vector<std::string> shards = {"bad1", "bad2"};
    std::string merged;
    EXPECT_TRUE(ResultMerger::Merge(MergePolicy::JSON_ARRAY, shards, merged));
    auto parsed = nlohmann::json::parse(merged);
    EXPECT_TRUE(parsed.is_array());
    EXPECT_EQ(parsed.size(), 0u);
}

// ==================== JSON_MERGE 测试 ====================

TEST(ResultMergerTest, JsonMerge_TwoObjects) {
    std::vector<std::string> shards = {
        R"({"a":1,"b":2})",
        R"({"c":3,"d":4})"
    };
    std::string merged;
    EXPECT_TRUE(ResultMerger::Merge(MergePolicy::JSON_MERGE, shards, merged));
    auto parsed = nlohmann::json::parse(merged);
    EXPECT_EQ(parsed["a"], 1);
    EXPECT_EQ(parsed["b"], 2);
    EXPECT_EQ(parsed["c"], 3);
    EXPECT_EQ(parsed["d"], 4);
}

TEST(ResultMergerTest, JsonMerge_OverlappingKeys_LaterOverrides) {
    std::vector<std::string> shards = {
        R"({"x":1})",
        R"({"x":99})"
    };
    std::string merged;
    EXPECT_TRUE(ResultMerger::Merge(MergePolicy::JSON_MERGE, shards, merged));
    auto parsed = nlohmann::json::parse(merged);
    EXPECT_EQ(parsed["x"], 99);
}

// ==================== NONE 测试 ====================

TEST(ResultMergerTest, None_ReturnsFalse) {
    std::vector<std::string> shards = {"data1", "data2"};
    std::string merged;
    EXPECT_FALSE(ResultMerger::Merge(MergePolicy::NONE, shards, merged));
    EXPECT_TRUE(merged.empty());
}

// ==================== 边界测试 ====================

TEST(ResultMergerTest, EmptyShards_ReturnsFalse) {
    std::vector<std::string> empty;
    std::string merged;
    EXPECT_FALSE(ResultMerger::Merge(MergePolicy::CONCAT, empty, merged));
    EXPECT_FALSE(ResultMerger::Merge(MergePolicy::JSON_ARRAY, empty, merged));
    EXPECT_FALSE(ResultMerger::Merge(MergePolicy::JSON_MERGE, empty, merged));
    EXPECT_FALSE(ResultMerger::Merge(MergePolicy::NONE, empty, merged));
}

// ==================== MergePolicyFromString 测试 ====================

TEST(MergePolicyTest, FromString_AllCases) {
    EXPECT_EQ(MergePolicyFromString("CONCAT"),     MergePolicy::CONCAT);
    EXPECT_EQ(MergePolicyFromString("JSON_ARRAY"), MergePolicy::JSON_ARRAY);
    EXPECT_EQ(MergePolicyFromString("JSON_MERGE"), MergePolicy::JSON_MERGE);
    EXPECT_EQ(MergePolicyFromString("NONE"),       MergePolicy::NONE);
    EXPECT_EQ(MergePolicyFromString("unknown"),    MergePolicy::JSON_ARRAY);
    EXPECT_EQ(MergePolicyFromString(""),           MergePolicy::JSON_ARRAY);
}

TEST(MergePolicyTest, ToString_AllCases) {
    EXPECT_EQ(MergePolicyToString(MergePolicy::CONCAT),     "CONCAT");
    EXPECT_EQ(MergePolicyToString(MergePolicy::JSON_ARRAY), "JSON_ARRAY");
    EXPECT_EQ(MergePolicyToString(MergePolicy::JSON_MERGE), "JSON_MERGE");
    EXPECT_EQ(MergePolicyToString(MergePolicy::NONE),       "NONE");
}

TEST(MergePolicyTest, RoundTrip) {
    for (auto p : {MergePolicy::CONCAT, MergePolicy::JSON_ARRAY,
                   MergePolicy::JSON_MERGE, MergePolicy::NONE}) {
        EXPECT_EQ(MergePolicyFromString(MergePolicyToString(p)), p);
    }
}

}  // namespace dcp
