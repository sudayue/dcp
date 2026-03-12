/**
 * @file ShardPolicy.cpp
 * @brief 分片策略实现文件
 *
 * 实现分片策略的解析和分片生成功能，支持：
 * - 频率数组切片：freqs = [100, 200, 300] -> 3 个分片
 * - 声源深度数组切片：srcDepths = [10, 20] -> 2 个分片
 * - 方位角数组切片：angles = [0, 90] -> 2 个分片
 * - 多数组组合：笛卡尔积
 *
 * @section shard_policy_impl_cartesian 笛卡尔积算法
 *
 * 当有多个分片策略时，使用笛卡尔积生成所有组合：
 * - frequency: [100, 200, 300]
 * - sourceDepth: [10, 20]
 * - 结果：[(100,10), (100,20), (200,10), (200,20), (300,10), (300,20)]
 *
 * @see dcp::ShardPolicy
 */

#include "ShardPolicy.h"

#include <sstream>
#include <algorithm>

namespace dcp {

// ============== ShardStrategy 实现 ==============

/**
 * @brief 解析字符串格式的值数组
 *
 * 将逗号分隔的字符串转换为数值数组。
 * 自动去除空白字符，忽略无效数值。
 *
 * @param rangeStr 格式: "value1,value2,value3" * @return 值数组，空字符串返回空数组
 *
 * @note 保持原始顺序，不排序去重
 */
std::vector<double> ShardStrategy::ParseBoundaries(const std::string& rangeStr) {
    std::vector<double> values;
    if (rangeStr.empty()) {
        return values;
    }

    std::stringstream ss(rangeStr);
    std::string item;
    while (std::getline(ss, item, ',')) {
        // 去除空白字符
        item.erase(std::remove_if(item.begin(), item.end(), ::isspace), item.end());
        if (!item.empty()) {
            try {
                values.push_back(std::stod(item));
            } catch (const std::exception&) {
                // 忽略无效的数值，继续处理下一个
            }
        }
    }
    // 保持原始顺序，不排序去重
    return values;
}

// ============== 工具函数实现 ==============

/**
 * @brief 将 ShardType 转换为字符串
 *
 * @param type 分片类型
 * @return 类型字符串（小写）
 */
std::string ShardTypeToString(ShardType type) {
    switch (type) {
        case ShardType::kFrequency:
            return "frequency";
        case ShardType::kSourceDepth:
            return "sourceDepth";
        case ShardType::kAngle:
            return "angle";
        case ShardType::kManual:
        default:
            return "manual";
    }
}

/**
 * @brief 将字符串转换为 ShardType
 *
 * @param str 类型字符串
 * @return 分片类型，无法识别时返回 kManual
 */
ShardType StringToShardType(const std::string& str) {
    if (str == "frequency") {
        return ShardType::kFrequency;
    } else if (str == "sourceDepth") {
        return ShardType::kSourceDepth;
    } else if (str == "angle") {
        return ShardType::kAngle;
    } else {
        return ShardType::kManual;
    }
}

// ============== ShardStrategyProcessor 实现 ==============

/**
 * @brief 生成多策略组合分片（笛卡尔积）
 *
 * 静态函数，计算多个策略的笛卡尔积。
 *
 * 算法流程：
 * 1. 为每个策略生成单策略分片列表
 * 2. 使用索引数组遍历所有组合
 * 3. 合并各策略的字段到最终配置
 *
 * @param strategy 分片策略（包含多个子策略）
 * @param baseConfig 基础配置
 * @return 分片配置列表
 */
static std::vector<nlohmann::json> GenerateMultiStrategyShards(
    const ShardStrategy& strategy,
    const nlohmann::json& baseConfig);

/**
 * @brief 解析单个策略
 *
 * @param typeStr 类型字符串
 * @param rangeStr 范围字符串
 * @param shardCount 分片数量（手动模式使用）
 * @return 分片策略
 */
ShardStrategy ShardStrategyProcessor::ParseStrategy(
    const std::string& typeStr,
    const std::string& rangeStr,
    int /*shardCount*/) {
    ShardStrategy strategy;
    ShardStrategyItem item;
    item.type = StringToShardType(typeStr);
    item.values = ShardStrategy::ParseBoundaries(rangeStr);
    item.shardCount = static_cast<int>(item.values.size());
    strategy.strategies.push_back(item);
    strategy.totalShardCount = item.shardCount > 0 ? item.shardCount : 1;
    return strategy;
}

/**
 * @brief 解析多个策略
 *
 * 计算笛卡尔积的总分片数。
 *
 * @param typeStrs 类型字符串列表
 * @param rangeStrs 范围字符串列表
 * @param shardCount 分片数量
 * @return 分片策略（包含多个子策略）
 */
ShardStrategy ShardStrategyProcessor::ParseStrategies(
    const std::vector<std::string>& typeStrs,
    const std::vector<std::string>& rangeStrs,
    int /*shardCount*/) {
    ShardStrategy strategy;

    size_t count = std::min(typeStrs.size(), rangeStrs.size());
    int totalShards = 1;

    for (size_t i = 0; i < count; ++i) {
        ShardStrategyItem item;
        item.type = StringToShardType(typeStrs[i]);
        item.values = ShardStrategy::ParseBoundaries(rangeStrs[i]);
        item.shardCount = static_cast<int>(item.values.size());

        strategy.strategies.push_back(item);
        // 计算笛卡尔积：总分片数 = 各策略分片数的乘积
        if (item.shardCount > 0) {
            totalShards *= item.shardCount;
        }
    }

    strategy.totalShardCount = totalShards > 0 ? totalShards : 1;
    return strategy;
}

/**
 * @brief 生成分片配置
 *
 * 主入口函数，根据策略类型分发到具体的分片方法。
 *
 * @param strategy 分片策略
 * @param baseConfig 基础配置
 * @param shardCount 分片数量（手动模式使用）
 * @return 分片配置列表
 */
std::vector<nlohmann::json> ShardStrategyProcessor::GenerateShards(
    const ShardStrategy& strategy,
    const nlohmann::json& baseConfig,
    int shardCount) {
    // 多策略模式：生成笛卡尔积
    if (!strategy.strategies.empty() && strategy.strategies.size() > 1) {
        return GenerateMultiStrategyShards(strategy, baseConfig);
    }

    // 单策略模式
    ShardType type = strategy.strategies.empty() ? ShardType::kManual : strategy.strategies[0].type;
    std::vector<double> values = strategy.strategies.empty() ? std::vector<double>() : strategy.strategies[0].values;

    // 手动分片或空数组时，按 shardCount 生成相同配置
    if (type == ShardType::kManual || values.empty()) {
        std::vector<nlohmann::json> shards;
        for (int i = 0; i < shardCount; ++i) {
            shards.push_back(baseConfig);
        }
        return shards;
    }

    // 按数组元素切片：每个值生成一个分片
    switch (type) {
        case ShardType::kFrequency:
            return SplitByFrequency(baseConfig, values);
        case ShardType::kSourceDepth:
            return SplitBySourceDepth(baseConfig, values);
        case ShardType::kAngle:
            return SplitByAngle(baseConfig, values);
        default:
            std::vector<nlohmann::json> shards;
            for (int i = 0; i < shardCount; ++i) {
                shards.push_back(baseConfig);
            }
            return shards;
    }
}

/**
 * @brief 生成多策略组合分片（笛卡尔积）
 *
 * 算法流程：
 * 1. 为每个策略生成单策略分片列表
 * 2. 使用索引数组遍历所有组合（类似 N 进制计数器）
 * 3. 合并各策略的相关字段到最终配置
 *
 * @param strategy 分片策略
 * @param baseConfig 基础配置
 * @return 分片配置列表
 */
static std::vector<nlohmann::json> GenerateMultiStrategyShards(
    const ShardStrategy& strategy,
    const nlohmann::json& baseConfig) {
    std::vector<nlohmann::json> result;

    // 步骤 1：为每个策略生成分片
    std::vector<std::vector<nlohmann::json>> strategyShards;

    for (const auto& item : strategy.strategies) {
        std::vector<nlohmann::json> shards;
        switch (item.type) {
            case ShardType::kFrequency:
                shards = ShardStrategyProcessor::SplitByFrequency(baseConfig, item.values);
                break;
            case ShardType::kSourceDepth:
                shards = ShardStrategyProcessor::SplitBySourceDepth(baseConfig, item.values);
                break;
            case ShardType::kAngle:
                shards = ShardStrategyProcessor::SplitByAngle(baseConfig, item.values);
                break;
            default:
                shards.push_back(baseConfig);
                break;
        }
        if (shards.empty()) {
            shards.push_back(baseConfig);
        }
        strategyShards.push_back(shards);
    }

    // 步骤 2：计算笛卡尔积
    // 使用索引数组遍历所有组合，类似 N 进制计数器
    std::vector<size_t> indices(strategyShards.size(), 0);
    while (true) {
        nlohmann::json combinedConfig = baseConfig;

        // 合并各策略的字段
        for (size_t i = 0; i < strategyShards.size(); ++i) {
            const auto& shard = strategyShards[i][indices[i]];
            ShardType type = strategy.strategies[i].type;

            // 只合并与当前策略类型相关的字段，避免覆盖其他策略的值
            for (auto& [key, value] : shard.items()) {
                bool shouldMerge = false;
                switch (type) {
                    case ShardType::kFrequency:
                        // 频率策略：合并包含 "freq" 的字段
                        shouldMerge = (key == "freq" || key.find("freq") != std::string::npos);
                        break;
                    case ShardType::kSourceDepth:
                        // 声源深度策略：合并包含 "SrcDepth" 的字段
                        shouldMerge = (key == "SrcDepth" || key.find("SrcDepth") != std::string::npos);
                        break;
                    case ShardType::kAngle:
                        // 方位角策略：合并包含 "angle" 的字段
                        shouldMerge = (key == "angle" || key == "Angle" || key.find("angle") != std::string::npos);
                        break;
                    default:
                        shouldMerge = (key == "bellhop");
                        break;
                }
                if (shouldMerge) {
                    combinedConfig[key] = value;
                }
            }
        }

        result.push_back(combinedConfig);

        // 步骤 3：递增索引（类似 N 进制加法）
        size_t i = 0;
        for (; i < indices.size(); ++i) {
            indices[i]++;
            if (indices[i] < strategyShards[i].size()) {
                break;  // 当前维度未溢出，继续
            }
            indices[i] = 0;  // 当前维度溢出，进位
        }
        if (i == indices.size()) {
            break;  // 所有维度都溢出，遍历完成
        }
    }

    return result;
}

/**
 * @brief 按频率数组切片
 *
 * 每个频率值生成一个分片，修改配置中的 freq 字段。
 *
 * 字段更新规则：
 * - 如果存在 "freq" 字段，直接更新
 * - 如果存在 "bellhop" 对象，更新 bellhop.freq
 *
 * @param config 基础配置
 * @param freqValues 频率值数组 (Hz)
 * @return 分片后的配置列表（每个频率一个分片）
 */
std::vector<nlohmann::json> ShardStrategyProcessor::SplitByFrequency(
    const nlohmann::json& config,
    const std::vector<double>& freqValues) {
    std::vector<nlohmann::json> shards;

    if (freqValues.empty()) {
        shards.push_back(config);
        return shards;
    }

    // 每个频率值生成一个分片
    for (size_t i = 0; i < freqValues.size(); ++i) {
        nlohmann::json shardConfig = config;
        double freq = freqValues[i];

        // 设置频率参数
        if (shardConfig.contains("freq")) {
            shardConfig["freq"] = freq;
        } else if (shardConfig.contains("bellhop")) {
            shardConfig["bellhop"]["freq"] = freq;
        }

        shards.push_back(shardConfig);
    }

    return shards;
}

/**
 * @brief 按声源深度数组切片
 *
 * 每个深度值生成一个分片，修改配置中的 SrcDepth 字段。
 *
 * 字段更新规则：
 * - 如果存在 "SrcDepth" 字段，直接更新
 * - 如果存在 "bellhop" 对象，更新 bellhop.SrcDepth
 *
 * @param config 基础配置
 * @param depthValues 深度值数组 (m)
 * @return 分片后的配置列表（每个深度一个分片）
 */
std::vector<nlohmann::json> ShardStrategyProcessor::SplitBySourceDepth(
    const nlohmann::json& config,
    const std::vector<double>& depthValues) {
    std::vector<nlohmann::json> shards;

    if (depthValues.empty()) {
        shards.push_back(config);
        return shards;
    }

    for (size_t i = 0; i < depthValues.size(); ++i) {
        nlohmann::json shardConfig = config;
        double depth = depthValues[i];

        // 设置声源深度参数
        if (shardConfig.contains("SrcDepth")) {
            shardConfig["SrcDepth"] = depth;
        } else if (shardConfig.contains("bellhop")) {
            shardConfig["bellhop"]["SrcDepth"] = depth;
        }

        shards.push_back(shardConfig);
    }

    return shards;
}

/**
 * @brief 按方位角数组切片
 *
 * 每个角度值生成一个分片，修改配置中的 angle/Angle 字段。
 *
 * 字段更新规则：
 * - 如果存在 "angle" 字段，更新 angle
 * - 如果存在 "Angle" 字段，更新 Angle
 * - 如果存在 "bellhop" 对象，更新 bellhop.angle
 *
 * @param config 基础配置
 * @param angleValues 角度值数组 (度)
 * @return 分片后的配置列表（每个角度一个分片）
 */
std::vector<nlohmann::json> ShardStrategyProcessor::SplitByAngle(
    const nlohmann::json& config,
    const std::vector<double>& angleValues) {
    std::vector<nlohmann::json> shards;

    if (angleValues.empty()) {
        shards.push_back(config);
        return shards;
    }

    for (size_t i = 0; i < angleValues.size(); ++i) {
        nlohmann::json shardConfig = config;
        double angle = angleValues[i];

        // 设置方位角参数
        if (shardConfig.contains("angle")) {
            shardConfig["angle"] = angle;
        } else if (shardConfig.contains("Angle")) {
            shardConfig["Angle"] = angle;
        } else if (shardConfig.contains("bellhop")) {
            shardConfig["bellhop"]["angle"] = angle;
        }

        shards.push_back(shardConfig);
    }

    return shards;
}

}  // namespace dcp
