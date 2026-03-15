/**
 * @file GenericShardProcessorTest.cpp
 * @brief GenericShardProcessor 通用分片处理器单元测试
 *
 * 测试 shardBy 声明式分片的解析、笛卡尔积展开和配置生成功能。
 */

#include <gtest/gtest.h>
#include "policy/GenericShardProcessor.h"
#include <nlohmann/json.hpp>

namespace dcp {

// ==================== 无 shardBy 测试 ====================

TEST(GenericShardProcessorTest, NoShardBy_ReturnsSingleShard) {
    nlohmann::json config = {{"freq", 100.0}, {"SrcDepth", 50.0}};
    auto shards = GenericShardProcessor::GenerateShards(config);
    ASSERT_EQ(shards.size(), 1);
    EXPECT_EQ(shards[0]["freq"], 100.0);
    EXPECT_EQ(shards[0]["SrcDepth"], 50.0);
}

TEST(GenericShardProcessorTest, EmptyShardBy_ReturnsSingleShard) {
    nlohmann::json config = {{"shardBy", nlohmann::json::array()}, {"freq", 100.0}};
    auto shards = GenericShardProcessor::GenerateShards(config);
    ASSERT_EQ(shards.size(), 1);
    EXPECT_EQ(shards[0]["freq"], 100.0);
    EXPECT_FALSE(shards[0].contains("shardBy"));
}

TEST(GenericShardProcessorTest, ShardByNotArray_ReturnsSingleShard) {
    nlohmann::json config = {{"shardBy", "freq"}, {"freq", 100.0}};
    auto shards = GenericShardProcessor::GenerateShards(config);
    ASSERT_EQ(shards.size(), 1);
}

// ==================== 单维度分片测试 ====================

TEST(GenericShardProcessorTest, SingleDimension_TwoValues) {
    nlohmann::json config = {
        {"shardBy", {"freq"}},
        {"freq", {100.0, 200.0}},
        {"SrcDepth", 50.0}
    };
    auto shards = GenericShardProcessor::GenerateShards(config);
    ASSERT_EQ(shards.size(), 2);
    EXPECT_EQ(shards[0]["freq"], 100.0);
    EXPECT_EQ(shards[0]["SrcDepth"], 50.0);
    EXPECT_EQ(shards[1]["freq"], 200.0);
    EXPECT_EQ(shards[1]["SrcDepth"], 50.0);
    EXPECT_FALSE(shards[0].contains("shardBy"));
}

TEST(GenericShardProcessorTest, SingleDimension_ArraySizeOne_NoSplit) {
    nlohmann::json config = {
        {"shardBy", {"freq"}},
        {"freq", {100.0}},
        {"SrcDepth", 50.0}
    };
    auto shards = GenericShardProcessor::GenerateShards(config);
    ASSERT_EQ(shards.size(), 1);
    // 数组 size=1 不参与拆分，保持原样
    EXPECT_TRUE(shards[0]["freq"].is_array());
    EXPECT_EQ(shards[0]["freq"][0], 100.0);
}

TEST(GenericShardProcessorTest, SingleDimension_ThreeValues) {
    nlohmann::json config = {
        {"shardBy", {"freq"}},
        {"freq", {100.0, 200.0, 300.0}}
    };
    auto shards = GenericShardProcessor::GenerateShards(config);
    ASSERT_EQ(shards.size(), 3);
    EXPECT_EQ(shards[0]["freq"], 100.0);
    EXPECT_EQ(shards[1]["freq"], 200.0);
    EXPECT_EQ(shards[2]["freq"], 300.0);
}

// ==================== 嵌套字段（bellhop.freq）测试 ====================

TEST(GenericShardProcessorTest, NestedField_InBellhopConfig) {
    nlohmann::json config = {
        {"shardBy", {"bellhop.freq"}},
        {"bellhop", {{"freq", {50.0, 150.0}}}}
    };
    // GenericShardProcessor 只支持顶层字段，不支持嵌套路径
    // 若 bellhop 是对象，shardBy 中的 "bellhop.freq" 不会匹配
    // 实际实现中 shardBy 只检查 inputConfig.contains(field)
    // "bellhop.freq" 不会匹配，所以无拆分
    auto shards = GenericShardProcessor::GenerateShards(config);
    ASSERT_EQ(shards.size(), 1);
}

TEST(GenericShardProcessorTest, TopLevelFreqs_InBellhopStyle) {
    nlohmann::json config = {
        {"shardBy", {"freqs"}},
        {"freqs", {100.0, 200.0}},
        {"srcDepths", {50.0}},
        {"angles", {0.0}}
    };
    auto shards = GenericShardProcessor::GenerateShards(config);
    ASSERT_EQ(shards.size(), 2);
    EXPECT_EQ(shards[0]["freqs"], 100.0);
    EXPECT_EQ(shards[1]["freqs"], 200.0);
}

// ==================== 多维度笛卡尔积测试 ====================

TEST(GenericShardProcessorTest, TwoDimensions_CartesianProduct) {
    nlohmann::json config = {
        {"shardBy", {"freq", "angle"}},
        {"freq", {100.0, 200.0}},
        {"angle", {0.0, 90.0}}
    };
    auto shards = GenericShardProcessor::GenerateShards(config);
    ASSERT_EQ(shards.size(), 4);
    EXPECT_EQ(shards[0]["freq"], 100.0);
    EXPECT_EQ(shards[0]["angle"], 0.0);
    EXPECT_EQ(shards[1]["freq"], 200.0);
    EXPECT_EQ(shards[1]["angle"], 0.0);
    EXPECT_EQ(shards[2]["freq"], 100.0);
    EXPECT_EQ(shards[2]["angle"], 90.0);
    EXPECT_EQ(shards[3]["freq"], 200.0);
    EXPECT_EQ(shards[3]["angle"], 90.0);
}

TEST(GenericShardProcessorTest, ThreeDimensions_CartesianProduct) {
    nlohmann::json config = {
        {"shardBy", {"freq", "srcDepth", "angle"}},
        {"freq", {100.0, 200.0}},
        {"srcDepth", {50.0, 100.0}},
        {"angle", {0.0, 90.0}}
    };
    auto shards = GenericShardProcessor::GenerateShards(config);
    ASSERT_EQ(shards.size(), 8);
}

// ==================== 混合：部分字段可拆分 ====================

TEST(GenericShardProcessorTest, MixedDimensions_OnlyMultiValuedSplit) {
    nlohmann::json config = {
        {"shardBy", {"freq", "angle"}},
        {"freq", {100.0, 200.0}},
        {"angle", {0.0}}  // size=1, 不拆分，保持数组
    };
    auto shards = GenericShardProcessor::GenerateShards(config);
    ASSERT_EQ(shards.size(), 2);
    EXPECT_EQ(shards[0]["freq"], 100.0);
    EXPECT_EQ(shards[0]["angle"][0], 0.0);
    EXPECT_EQ(shards[1]["freq"], 200.0);
}

// ==================== shardBy 字段不存在 ====================

TEST(GenericShardProcessorTest, ShardByFieldNotInConfig_Ignored) {
    nlohmann::json config = {
        {"shardBy", {"nonexistent", "freq"}},
        {"freq", {100.0, 200.0}}
    };
    auto shards = GenericShardProcessor::GenerateShards(config);
    ASSERT_EQ(shards.size(), 2);
}

// ==================== 兼容旧格式 freqs/srcDepths/angles ====================

TEST(GenericShardProcessorTest, LegacyFormat_WithShardBy) {
    nlohmann::json config = {
        {"shardBy", {"freqs", "srcDepths", "angles"}},
        {"freqs", {100, 200}},
        {"srcDepths", {50}},
        {"angles", {0}}
    };
    auto shards = GenericShardProcessor::GenerateShards(config);
    ASSERT_EQ(shards.size(), 2);
    EXPECT_EQ(shards[0]["freqs"], 100);
    EXPECT_EQ(shards[1]["freqs"], 200);
}

}  // namespace dcp
