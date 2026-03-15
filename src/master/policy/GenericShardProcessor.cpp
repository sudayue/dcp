/**
 * @file GenericShardProcessor.cpp
 * @brief 通用声明式分片处理器实现
 */

#include "policy/GenericShardProcessor.h"

namespace dcp {

std::vector<nlohmann::json> GenericShardProcessor::GenerateShards(
    const nlohmann::json& inputConfig) {

    // 无 shardBy 或 shardBy 不是数组 → 单任务不分片
    if (!inputConfig.contains("shardBy") ||
        !inputConfig["shardBy"].is_array() ||
        inputConfig["shardBy"].empty()) {
        nlohmann::json single = inputConfig;
        single.erase("shardBy");
        return {single};
    }

    const auto& shardByFields = inputConfig["shardBy"];

    // 收集需要拆分的字段名及对应的值数组
    struct ShardDimension {
        std::string field;
        nlohmann::json values;  // 原始数组
    };
    std::vector<ShardDimension> dimensions;

    for (const auto& fieldVal : shardByFields) {
        if (!fieldVal.is_string()) continue;
        std::string field = fieldVal.get<std::string>();

        if (!inputConfig.contains(field)) continue;
        const auto& fieldData = inputConfig[field];

        // 只拆分 size > 1 的数组
        if (fieldData.is_array() && fieldData.size() > 1) {
            dimensions.push_back({field, fieldData});
        }
    }

    // 没有可拆分的字段 → 单任务
    if (dimensions.empty()) {
        nlohmann::json single = inputConfig;
        single.erase("shardBy");
        return {single};
    }

    // 笛卡尔积展开
    std::vector<nlohmann::json> results;

    // 计算总组合数
    size_t totalCombinations = 1;
    for (const auto& dim : dimensions) {
        totalCombinations *= dim.values.size();
    }
    results.reserve(totalCombinations);

    // N 进制计数器遍历
    std::vector<size_t> indices(dimensions.size(), 0);
    for (size_t combo = 0; combo < totalCombinations; ++combo) {
        nlohmann::json shard = inputConfig;
        shard.erase("shardBy");

        for (size_t d = 0; d < dimensions.size(); ++d) {
            shard[dimensions[d].field] = dimensions[d].values[indices[d]];
        }

        results.push_back(std::move(shard));

        // 递增索引
        for (size_t d = 0; d < indices.size(); ++d) {
            indices[d]++;
            if (indices[d] < dimensions[d].values.size()) break;
            indices[d] = 0;
        }
    }

    return results;
}

}  // namespace dcp
