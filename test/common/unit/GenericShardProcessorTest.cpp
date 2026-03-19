/**
 * @file GenericShardProcessorTest.cpp
 * @brief GenericShardProcessor 通用分片处理器单元测试
 *
 * 测试 shardBy 声明式分片的解析、笛卡尔积展开和配置生成功能。
 *
 * 关键行为：分片后的字段值被包装为单元素数组（而非裸标量），
 * 以确保与 bellhop 等算法的 JSON 解析器兼容（期望数组格式如 SrcDepth: [50]）。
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
    // 分片后字段包装为单元素数组
    ASSERT_TRUE(shards[0]["freq"].is_array());
    EXPECT_EQ(shards[0]["freq"][0], 100.0);
    EXPECT_EQ(shards[0]["SrcDepth"], 50.0);  // 非分片字段保持原样
    ASSERT_TRUE(shards[1]["freq"].is_array());
    EXPECT_EQ(shards[1]["freq"][0], 200.0);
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
    // 数组 size=1 不参与拆分，保持原始数组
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
    ASSERT_TRUE(shards[0]["freq"].is_array());
    EXPECT_EQ(shards[0]["freq"][0], 100.0);
    ASSERT_TRUE(shards[1]["freq"].is_array());
    EXPECT_EQ(shards[1]["freq"][0], 200.0);
    ASSERT_TRUE(shards[2]["freq"].is_array());
    EXPECT_EQ(shards[2]["freq"][0], 300.0);
}

// ==================== 数组包装行为验证（核心修复）====================

TEST(GenericShardProcessorTest, ArrayWrapping_ShardedFieldBecomeSingleElementArray) {
    nlohmann::json config = {
        {"shardBy", {"SrcDepth"}},
        {"SrcDepth", {50.0, 100.0}}
    };
    auto shards = GenericShardProcessor::GenerateShards(config);
    ASSERT_EQ(shards.size(), 2);

    // 分片后 SrcDepth 必须是单元素数组，而非裸标量
    ASSERT_TRUE(shards[0]["SrcDepth"].is_array());
    ASSERT_EQ(shards[0]["SrcDepth"].size(), 1u);
    EXPECT_EQ(shards[0]["SrcDepth"][0], 50.0);

    ASSERT_TRUE(shards[1]["SrcDepth"].is_array());
    ASSERT_EQ(shards[1]["SrcDepth"].size(), 1u);
    EXPECT_EQ(shards[1]["SrcDepth"][0], 100.0);
}

TEST(GenericShardProcessorTest, ScalarField_NotInShardBy_Unchanged) {
    nlohmann::json config = {
        {"shardBy", {"freq"}},
        {"freq", {100.0, 200.0}},
        {"NumThreads", 4},         // 标量，不参与分片
        {"RunType", "Coherent"},    // 字符串，不参与分片
    };
    auto shards = GenericShardProcessor::GenerateShards(config);
    ASSERT_EQ(shards.size(), 2);
    // 非分片字段保持原始类型（标量）
    EXPECT_EQ(shards[0]["NumThreads"], 4);
    EXPECT_EQ(shards[0]["RunType"], "Coherent");
    EXPECT_EQ(shards[1]["NumThreads"], 4);
    EXPECT_EQ(shards[1]["RunType"], "Coherent");
}

// ==================== 嵌套字段（bellhop.freq）测试 ====================

TEST(GenericShardProcessorTest, NestedField_InBellhopConfig) {
    nlohmann::json config = {
        {"shardBy", {"bellhop.freq"}},
        {"bellhop", {{"freq", {50.0, 150.0}}}}
    };
    // GenericShardProcessor 只支持顶层字段，不支持嵌套路径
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
    ASSERT_TRUE(shards[0]["freqs"].is_array());
    EXPECT_EQ(shards[0]["freqs"][0], 100.0);
    ASSERT_TRUE(shards[1]["freqs"].is_array());
    EXPECT_EQ(shards[1]["freqs"][0], 200.0);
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
    // 笛卡尔积顺序: freq 在外层变化慢，angle 在内层变化快
    EXPECT_EQ(shards[0]["freq"][0], 100.0);
    EXPECT_EQ(shards[0]["angle"][0], 0.0);
    EXPECT_EQ(shards[1]["freq"][0], 200.0);
    EXPECT_EQ(shards[1]["angle"][0], 0.0);
    EXPECT_EQ(shards[2]["freq"][0], 100.0);
    EXPECT_EQ(shards[2]["angle"][0], 90.0);
    EXPECT_EQ(shards[3]["freq"][0], 200.0);
    EXPECT_EQ(shards[3]["angle"][0], 90.0);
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
    // 每个分片的各字段均为单元素数组
    for (const auto& shard : shards) {
        EXPECT_TRUE(shard["freq"].is_array());
        EXPECT_EQ(shard["freq"].size(), 1u);
        EXPECT_TRUE(shard["srcDepth"].is_array());
        EXPECT_EQ(shard["srcDepth"].size(), 1u);
        EXPECT_TRUE(shard["angle"].is_array());
        EXPECT_EQ(shard["angle"].size(), 1u);
    }
}

// ==================== 混合：部分字段可拆分 ====================

TEST(GenericShardProcessorTest, MixedDimensions_OnlyMultiValuedSplit) {
    nlohmann::json config = {
        {"shardBy", {"freq", "angle"}},
        {"freq", {100.0, 200.0}},
        {"angle", {0.0}}  // size=1, 不拆分，保持原始数组
    };
    auto shards = GenericShardProcessor::GenerateShards(config);
    ASSERT_EQ(shards.size(), 2);
    EXPECT_EQ(shards[0]["freq"][0], 100.0);
    EXPECT_EQ(shards[0]["angle"][0], 0.0);  // size=1 保持原始数组
    EXPECT_EQ(shards[1]["freq"][0], 200.0);
}

// ==================== shardBy 字段不存在 ====================

TEST(GenericShardProcessorTest, ShardByFieldNotInConfig_Ignored) {
    nlohmann::json config = {
        {"shardBy", {"nonexistent", "freq"}},
        {"freq", {100.0, 200.0}}
    };
    auto shards = GenericShardProcessor::GenerateShards(config);
    ASSERT_EQ(shards.size(), 2);
    EXPECT_EQ(shards[0]["freq"][0], 100.0);
    EXPECT_EQ(shards[1]["freq"][0], 200.0);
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
    EXPECT_EQ(shards[0]["freqs"][0], 100);
    EXPECT_EQ(shards[1]["freqs"][0], 200);
}

}  // namespace dcp
