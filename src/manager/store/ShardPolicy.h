/**
 * @file ShardPolicy.h
 * @brief 分片策略头文件
 *
 * 支持按数组元素切片：
 * - 频率数组：freqs = [100, 200, 300] -> 3个分片
 * - 声源深度数组：srcDepths = [10, 20] -> 2个分片
 * - 方位角数组：angles = [0, 90] -> 2个分片
 * - 多数组组合：笛卡尔积
 */

#ifndef DCP_MANAGER_STORE_SHARD_POLICY_H
#define DCP_MANAGER_STORE_SHARD_POLICY_H

#include <string>
#include <vector>
#include <memory>
#include <nlohmann/json.hpp>

namespace dcp {

/**
 * @enum ShardType
 * @brief 分片类型枚举
 */
enum class ShardType {
    kFrequency,      // 频率分片
    kSourceDepth,    // 声源深度分片
    kAngle,          // 方位角分片
    kManual          // 手动分片（不拆分）
};

/**
 * @struct ShardStrategyItem
 * @brief 单个分片策略配置
 */
struct ShardStrategyItem {
    ShardType type;                 ///< 分片类型
    std::vector<double> values;     ///< 分片值数组（每个值对应一个分片）
    int shardCount;                 ///< 分片数量

    ShardStrategyItem() : type(ShardType::kManual), shardCount(0) {}
};

/**
 * @struct ShardStrategy
 * @brief 分片策略配置（支持多策略）
 */
struct ShardStrategy {
    std::vector<ShardStrategyItem> strategies;  // 策略列表（支持多选）
    int totalShardCount;                         // 总分片数量

    ShardStrategy() : totalShardCount(1) {}

    /**
     * @brief 解析字符串格式的值数组
     * @param rangeStr 格式: "value1,value2,value3"
     * @return 值数组
     */
    static std::vector<double> ParseBoundaries(const std::string& rangeStr);
};

/**
 * @struct ShardInfo
 * @brief 单个分片信息
 */
struct ShardInfo {
    int shardIndex;                   // 分片索引 [0, shardCount-1]
    std::string taskId;               // 生成的Task ID
    nlohmann::json shardConfig;       // 当前分片的配置
};

/**
 * @class ShardStrategyProcessor
 * @brief 分片策略处理器
 *
 * 负责根据策略类型生成不同的分片配置
 */
class ShardStrategyProcessor {
public:
    /**
     * @brief 根据策略类型生成分片配置
     * @param strategy 分片策略
     * @param baseConfig 基础配置（JSON格式）
     * @param shardCount 分片数量
     * @return 分片配置列表
     */
    static std::vector<nlohmann::json> GenerateShards(
        const ShardStrategy& strategy,
        const nlohmann::json& baseConfig,
        int shardCount);

    /**
     * @brief 根据策略类型从请求字符串生成策略
     * @param typeStr 类型字符串 ("frequency", "sourceDepth", "angle", "manual")
     * @param rangeStr 范围字符串 ("value1,value2,...")
     * @param shardCount 分片数量
     * @return 分片策略
     */
    static ShardStrategy ParseStrategy(
        const std::string& typeStr,
        const std::string& rangeStr,
        int shardCount);

    /**
     * @brief 根据多个策略类型生成策略列表
     * @param typeStrs 类型字符串列表
     * @param rangeStrs 范围字符串列表
     * @param shardCount 分片数量
     * @return 分片策略（包含多个子策略）
     */
    static ShardStrategy ParseStrategies(
        const std::vector<std::string>& typeStrs,
        const std::vector<std::string>& rangeStrs,
        int shardCount);

    /**
     * @brief 按频率数组切片
     * @param config 基础配置
     * @param freqValues 频率值数组 (Hz)
     * @return 分片后的配置列表（每个频率一个分片）
     */
    static std::vector<nlohmann::json> SplitByFrequency(
        const nlohmann::json& config,
        const std::vector<double>& freqValues);

    /**
     * @brief 按声源深度数组切片
     * @param config 基础配置
     * @param depthValues 深度值数组 (m)
     * @return 分片后的配置列表（每个深度一个分片）
     */
    static std::vector<nlohmann::json> SplitBySourceDepth(
        const nlohmann::json& config,
        const std::vector<double>& depthValues);

    /**
     * @brief 按方位角数组切片
     * @param config 基础配置
     * @param angleValues 角度值数组 (度)
     * @return 分片后的配置列表（每个角度一个分片）
     */
    static std::vector<nlohmann::json> SplitByAngle(
        const nlohmann::json& config,
        const std::vector<double>& angleValues);
};

/**
 * @brief 将ShardType转换为字符串
 * @param type 分片类型
 * @return 类型字符串
 */
std::string ShardTypeToString(ShardType type);

/**
 * @brief 将字符串转换为ShardType
 * @param str 类型字符串
 * @return 分片类型
 */
ShardType StringToShardType(const std::string& str);

}  // namespace dcp

#endif  // DCP_MANAGER_STORE_SHARD_POLICY_H
