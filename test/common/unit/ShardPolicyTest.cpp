/**
 * @file ShardPolicyTest.cpp
 * @brief ShardPolicy 分片策略单元测试
 *
 * 测试分片策略的解析、边界计算和配置生成功能。
 */

#include <gtest/gtest.h>
#include "policy/ShardPolicy.h"

namespace dcp {

// ==================== ShardStrategy::ParseBoundaries 测试 ====================

TEST(ShardStrategyTest, ParseBoundaries_ValidInput) {
    std::vector<double> boundaries = ShardStrategy::ParseBoundaries("100,200,300");
    ASSERT_EQ(boundaries.size(), 3);
    EXPECT_EQ(boundaries[0], 100.0);
    EXPECT_EQ(boundaries[1], 200.0);
    EXPECT_EQ(boundaries[2], 300.0);
}

TEST(ShardStrategyTest, ParseBoundaries_WithSpaces) {
    std::vector<double> boundaries = ShardStrategy::ParseBoundaries("100, 200 , 300 ");
    ASSERT_EQ(boundaries.size(), 3);
    EXPECT_EQ(boundaries[0], 100.0);
    EXPECT_EQ(boundaries[1], 200.0);
    EXPECT_EQ(boundaries[2], 300.0);
}

TEST(ShardStrategyTest, ParseBoundaries_EmptyInput) {
    std::vector<double> boundaries = ShardStrategy::ParseBoundaries("");
    EXPECT_EQ(boundaries.size(), 0);
}

TEST(ShardStrategyTest, ParseBoundaries_SingleValue) {
    std::vector<double> boundaries = ShardStrategy::ParseBoundaries("150");
    ASSERT_EQ(boundaries.size(), 1);
    EXPECT_EQ(boundaries[0], 150.0);
}

TEST(ShardStrategyTest, ParseBoundaries_KeepsDuplicates) {
    // 数组元素切片：保留重复值（不去重）
    std::vector<double> boundaries = ShardStrategy::ParseBoundaries("100,200,100,300,200");
    ASSERT_EQ(boundaries.size(), 5);
    EXPECT_EQ(boundaries[0], 100.0);
    EXPECT_EQ(boundaries[1], 200.0);
    EXPECT_EQ(boundaries[2], 100.0);  // 重复值保留
    EXPECT_EQ(boundaries[3], 300.0);
    EXPECT_EQ(boundaries[4], 200.0);  // 重复值保留
}

TEST(ShardStrategyTest, ParseBoundaries_KeepsOriginalOrder) {
    // 数组元素切片：保持原始顺序（不排序）
    std::vector<double> boundaries = ShardStrategy::ParseBoundaries("300,100,200");
    ASSERT_EQ(boundaries.size(), 3);
    EXPECT_EQ(boundaries[0], 300.0);  // 保持原始顺序
    EXPECT_EQ(boundaries[1], 100.0);
    EXPECT_EQ(boundaries[2], 200.0);
}

// ==================== ShardType 转换测试 ====================

TEST(ShardStrategyTest, StringToShardType_Frequency) {
    EXPECT_EQ(StringToShardType("frequency"), ShardType::kFrequency);
}

TEST(ShardStrategyTest, StringToShardType_SourceDepth) {
    EXPECT_EQ(StringToShardType("sourceDepth"), ShardType::kSourceDepth);
}

TEST(ShardStrategyTest, StringToShardType_Angle) {
    EXPECT_EQ(StringToShardType("angle"), ShardType::kAngle);
}

TEST(ShardStrategyTest, StringToShardType_Manual) {
    EXPECT_EQ(StringToShardType("manual"), ShardType::kManual);
}

TEST(ShardStrategyTest, StringToShardType_Unknown) {
    EXPECT_EQ(StringToShardType("unknown"), ShardType::kManual);
}

TEST(ShardStrategyTest, ShardTypeToString_Frequency) {
    EXPECT_EQ(ShardTypeToString(ShardType::kFrequency), "frequency");
}

TEST(ShardStrategyTest, ShardTypeToString_SourceDepth) {
    EXPECT_EQ(ShardTypeToString(ShardType::kSourceDepth), "sourceDepth");
}

TEST(ShardStrategyTest, ShardTypeToString_Angle) {
    EXPECT_EQ(ShardTypeToString(ShardType::kAngle), "angle");
}

TEST(ShardStrategyTest, ShardTypeToString_Manual) {
    EXPECT_EQ(ShardTypeToString(ShardType::kManual), "manual");
}

// ==================== ShardStrategyProcessor::ParseStrategy 测试 ====================

TEST(ShardStrategyProcessorTest, ParseStrategy_Frequency) {
    ShardStrategy strategy = ShardStrategyProcessor::ParseStrategy("frequency", "100,200", 2);
    ASSERT_FALSE(strategy.strategies.empty());
    EXPECT_EQ(strategy.strategies[0].type, ShardType::kFrequency);
    ASSERT_EQ(strategy.strategies[0].values.size(), 2);
    EXPECT_EQ(strategy.strategies[0].values[0], 100.0);
    EXPECT_EQ(strategy.strategies[0].values[1], 200.0);
    EXPECT_EQ(strategy.strategies[0].shardCount, 2);
}

TEST(ShardStrategyProcessorTest, ParseStrategy_SourceDepth) {
    ShardStrategy strategy = ShardStrategyProcessor::ParseStrategy("sourceDepth", "50,100,200", 3);
    ASSERT_FALSE(strategy.strategies.empty());
    EXPECT_EQ(strategy.strategies[0].type, ShardType::kSourceDepth);
    ASSERT_EQ(strategy.strategies[0].values.size(), 3);
    EXPECT_EQ(strategy.strategies[0].values[0], 50.0);
    EXPECT_EQ(strategy.strategies[0].shardCount, 3);
}

TEST(ShardStrategyProcessorTest, ParseStrategy_Angle) {
    ShardStrategy strategy = ShardStrategyProcessor::ParseStrategy("angle", "-90,0,90", 3);
    ASSERT_FALSE(strategy.strategies.empty());
    EXPECT_EQ(strategy.strategies[0].type, ShardType::kAngle);
    ASSERT_EQ(strategy.strategies[0].values.size(), 3);
    EXPECT_EQ(strategy.strategies[0].values[0], -90.0);
    EXPECT_EQ(strategy.strategies[0].shardCount, 3);
}

TEST(ShardStrategyProcessorTest, ParseStrategy_Manual) {
    ShardStrategy strategy = ShardStrategyProcessor::ParseStrategy("manual", "", 2);
    ASSERT_FALSE(strategy.strategies.empty());
    EXPECT_EQ(strategy.strategies[0].type, ShardType::kManual);
    EXPECT_EQ(strategy.strategies[0].values.size(), 0);
    EXPECT_EQ(strategy.strategies[0].shardCount, 0);  // 空数组 = 0个分片
}

// ==================== ShardStrategyProcessor::GenerateShards 测试 ====================

TEST(ShardStrategyProcessorTest, GenerateShards_Manual) {
    nlohmann::json config = {{"freq", 100.0}, {"SrcDepth", 50.0}};
    ShardStrategy strategy;
    ShardStrategyItem item;
    item.type = ShardType::kManual;
    item.shardCount = 3;
    strategy.strategies.push_back(item);

    std::vector<nlohmann::json> shards = ShardStrategyProcessor::GenerateShards(strategy, config, 3);
    ASSERT_EQ(shards.size(), 3);
    for (const auto& shard : shards) {
        EXPECT_EQ(shard["freq"], 100.0);
        EXPECT_EQ(shard["SrcDepth"], 50.0);
    }
}

TEST(ShardStrategyProcessorTest, GenerateShards_EmptyBoundaries) {
    nlohmann::json config = {{"freq", 100.0}};
    ShardStrategy strategy;
    ShardStrategyItem item;
    item.type = ShardType::kFrequency;
    item.values = {};
    item.shardCount = 2;
    strategy.strategies.push_back(item);

    std::vector<nlohmann::json> shards = ShardStrategyProcessor::GenerateShards(strategy, config, 2);
    ASSERT_EQ(shards.size(), 2);
    for (const auto& shard : shards) {
        EXPECT_EQ(shard["freq"], 100.0);
    }
}

// ==================== SplitByFrequency 测试 ====================

TEST(ShardStrategyProcessorTest, SplitByFrequency_TwoValues) {
    nlohmann::json config = {{"freq", 150.0}};
    std::vector<double> values = {100.0, 200.0};

    std::vector<nlohmann::json> shards = ShardStrategyProcessor::SplitByFrequency(config, values);

    // 数组元素切片：2个值 -> 2个分片
    ASSERT_EQ(shards.size(), 2);

    // 第一个分片：freq = 100
    EXPECT_EQ(shards[0]["freq"], 100.0);

    // 第二个分片：freq = 200
    EXPECT_EQ(shards[1]["freq"], 200.0);
}

TEST(ShardStrategyProcessorTest, SplitByFrequency_InBellhopConfig) {
    nlohmann::json config = {
        {"bellhop", {
            {"freq", 100.0}
        }}
    };
    std::vector<double> values = {50.0, 150.0};

    std::vector<nlohmann::json> shards = ShardStrategyProcessor::SplitByFrequency(config, values);

    // 数组元素切片：2个值 -> 2个分片
    ASSERT_EQ(shards.size(), 2);
    EXPECT_EQ(shards[0]["bellhop"]["freq"], 50.0);
    EXPECT_EQ(shards[1]["bellhop"]["freq"], 150.0);
}

// ==================== SplitBySourceDepth 测试 ====================

TEST(ShardStrategyProcessorTest, SplitBySourceDepth_TwoValues) {
    nlohmann::json config = {{"SrcDepth", 75.0}};
    std::vector<double> values = {50.0, 100.0};

    std::vector<nlohmann::json> shards = ShardStrategyProcessor::SplitBySourceDepth(config, values);

    // 数组元素切片：2个值 -> 2个分片
    ASSERT_EQ(shards.size(), 2);
    EXPECT_EQ(shards[0]["SrcDepth"], 50.0);
    EXPECT_EQ(shards[1]["SrcDepth"], 100.0);
}

// ==================== SplitByAngle 测试 ====================

TEST(ShardStrategyProcessorTest, SplitByAngle_ThreeValues) {
    nlohmann::json config = {{"angle", 0.0}};
    std::vector<double> values = {-90.0, 0.0, 90.0};

    std::vector<nlohmann::json> shards = ShardStrategyProcessor::SplitByAngle(config, values);

    // 数组元素切片：3个值 -> 3个分片
    ASSERT_EQ(shards.size(), 3);

    EXPECT_EQ(shards[0]["angle"], -90.0);
    EXPECT_EQ(shards[1]["angle"], 0.0);
    EXPECT_EQ(shards[2]["angle"], 90.0);
}

// ==================== ShardStrategyProcessor::ParseStrategies 多策略测试 ====================

TEST(ShardStrategyProcessorTest, ParseStrategies_TwoStrategies) {
    std::vector<std::string> typeStrs = {"frequency", "angle"};
    std::vector<std::string> rangeStrs = {"100,200", "-90,0,90"};

    ShardStrategy strategy = ShardStrategyProcessor::ParseStrategies(typeStrs, rangeStrs, 4);

    ASSERT_EQ(strategy.strategies.size(), 2);
    EXPECT_EQ(strategy.strategies[0].type, ShardType::kFrequency);
    ASSERT_EQ(strategy.strategies[0].values.size(), 2);
    EXPECT_EQ(strategy.strategies[0].values[0], 100.0);
    EXPECT_EQ(strategy.strategies[0].values[1], 200.0);

    EXPECT_EQ(strategy.strategies[1].type, ShardType::kAngle);
    ASSERT_EQ(strategy.strategies[1].values.size(), 3);
    EXPECT_EQ(strategy.strategies[1].values[0], -90.0);

    // 2 frequency shards * 3 angle shards = 6 total
    EXPECT_EQ(strategy.totalShardCount, 6);
}

TEST(ShardStrategyProcessorTest, ParseStrategies_ThreeStrategies) {
    std::vector<std::string> typeStrs = {"frequency", "sourceDepth", "angle"};
    std::vector<std::string> rangeStrs = {"100,200", "50,100", "-90,0"};

    ShardStrategy strategy = ShardStrategyProcessor::ParseStrategies(typeStrs, rangeStrs, 4);

    ASSERT_EQ(strategy.strategies.size(), 3);
    EXPECT_EQ(strategy.strategies[0].type, ShardType::kFrequency);
    EXPECT_EQ(strategy.strategies[1].type, ShardType::kSourceDepth);
    EXPECT_EQ(strategy.strategies[2].type, ShardType::kAngle);

    // 2 freq * 2 depth * 2 angle = 8 total
    EXPECT_EQ(strategy.totalShardCount, 8);
}

TEST(ShardStrategyProcessorTest, ParseStrategies_EmptyRanges) {
    std::vector<std::string> typeStrs = {"frequency", "angle"};
    std::vector<std::string> rangeStrs = {"", ""};

    ShardStrategy strategy = ShardStrategyProcessor::ParseStrategies(typeStrs, rangeStrs, 4);

    ASSERT_EQ(strategy.strategies.size(), 2);
    EXPECT_TRUE(strategy.strategies[0].values.empty());
    EXPECT_TRUE(strategy.strategies[1].values.empty());
    // 无值时每个 1 分片，故 1 * 1 = 1
    EXPECT_EQ(strategy.totalShardCount, 1);
}

// ==================== Manual 策略测试（不分片）====================

TEST(ShardStrategyProcessorTest, ManualStrategy_SingleShard) {
    nlohmann::json config = {{"freq", 100.0}, {"SrcDepth", 50.0}, {"angle", 45.0}};
    ShardStrategy strategy;
    ShardStrategyItem item;
    item.type = ShardType::kManual;
    item.shardCount = 1;
    item.values = {};
    strategy.strategies.push_back(item);
    strategy.totalShardCount = 1;

    std::vector<nlohmann::json> shards = ShardStrategyProcessor::GenerateShards(strategy, config, 1);

    // 手动策略应该返回单个分片，不做拆分
    ASSERT_EQ(shards.size(), 1);
    EXPECT_EQ(shards[0]["freq"], 100.0);
    EXPECT_EQ(shards[0]["SrcDepth"], 50.0);
    EXPECT_EQ(shards[0]["angle"], 45.0);
}

// ==================== GenerateShards 多策略组合测试 ====================

TEST(ShardStrategyProcessorTest, GenerateMultiStrategyShards_FrequencyAndAngle) {
    nlohmann::json config = {{"freq", 150.0}, {"angle", 0.0}};
    ShardStrategy strategy;
    ShardStrategyItem item1;
    item1.type = ShardType::kFrequency;
    item1.values = {100.0, 200.0};  // 2 shards: freq=100, freq=200
    item1.shardCount = 2;
    strategy.strategies.push_back(item1);

    ShardStrategyItem item2;
    item2.type = ShardType::kAngle;
    item2.values = {0.0, 90.0};  // 2 shards: angle=0, angle=90
    item2.shardCount = 2;
    strategy.strategies.push_back(item2);

    std::vector<nlohmann::json> shards = ShardStrategyProcessor::GenerateShards(strategy, config, 4);

    // 2 freq shards * 2 angle shards = 4 total
    ASSERT_EQ(shards.size(), 4);

    // 验证分片配置正确
    // 第一个分片: freq=100, angle=0
    EXPECT_EQ(shards[0]["freq"], 100.0);
    EXPECT_EQ(shards[0]["angle"], 0.0);
    // 第二个分片: freq=200, angle=0
    EXPECT_EQ(shards[1]["freq"], 200.0);
    EXPECT_EQ(shards[1]["angle"], 0.0);
    // 第三个分片: freq=100, angle=90
    EXPECT_EQ(shards[2]["freq"], 100.0);
    EXPECT_EQ(shards[2]["angle"], 90.0);
    // 第四个分片: freq=200, angle=90
    EXPECT_EQ(shards[3]["freq"], 200.0);
    EXPECT_EQ(shards[3]["angle"], 90.0);
}

TEST(ShardStrategyProcessorTest, GenerateMultiStrategyShards_ThreeStrategies) {
    nlohmann::json config = {{"freq", 150.0}, {"SrcDepth", 75.0}, {"angle", 0.0}};
    ShardStrategy strategy;
    ShardStrategyItem item1;
    item1.type = ShardType::kFrequency;
    item1.values = {100.0, 200.0};  // 2 shards
    strategy.strategies.push_back(item1);

    ShardStrategyItem item2;
    item2.type = ShardType::kSourceDepth;
    item2.values = {50.0, 100.0};  // 2 shards
    strategy.strategies.push_back(item2);

    ShardStrategyItem item3;
    item3.type = ShardType::kAngle;
    item3.values = {0.0, 90.0};  // 2 shards
    strategy.strategies.push_back(item3);

    std::vector<nlohmann::json> shards = ShardStrategyProcessor::GenerateShards(strategy, config, 8);

    // 2 * 2 * 2 = 8 total
    ASSERT_EQ(shards.size(), 8);
}

}  // namespace dcp
