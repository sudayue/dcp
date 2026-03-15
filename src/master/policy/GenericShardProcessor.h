/**
 * @file GenericShardProcessor.h
 * @brief 通用声明式分片处理器
 *
 * 从用户 JSON 中读取 shardBy 数组声明，对每个声明的字段做"数组拆单值"的笛卡尔积。
 * 框架不感知字段的业务语义，只做通用拆分。
 */

#ifndef DCP_MASTER_POLICY_GENERIC_SHARD_PROCESSOR_H
#define DCP_MASTER_POLICY_GENERIC_SHARD_PROCESSOR_H

#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace dcp {

class GenericShardProcessor {
public:
    /**
     * @brief 根据 shardBy 声明生成分片
     *
     * - 无 shardBy 或 shardBy 为空 → 返回单元素（不分片）
     * - shardBy 中声明的字段如果对应数组且 size > 1，则拆分
     * - 多字段笛卡尔积展开
     * - 每个分片配置中删除 shardBy 字段
     *
     * @param inputConfig 完整输入 JSON
     * @return 分片后的 JSON 列表
     */
    static std::vector<nlohmann::json> GenerateShards(const nlohmann::json& inputConfig);
};

}  // namespace dcp

#endif  // DCP_MASTER_POLICY_GENERIC_SHARD_PROCESSOR_H
