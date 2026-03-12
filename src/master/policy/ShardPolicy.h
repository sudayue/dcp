/**
 * @file ShardPolicy.h
 * @brief 分片策略头文件
 *
 * 定义作业分片策略，支持将一个大作业拆分为多个并行执行的小任务。
 *
 * @section shard_policy_design 设计原理
 *
 * 分片策略用于将计算任务按参数维度拆分：
 * - 频率数组：freqs = [100, 200, 300] -> 3 个分片
 * - 声源深度数组：srcDepths = [10, 20] -> 2 个分片
 * - 方位角数组：angles = [0, 90] -> 2 个分片
 * - 多数组组合：笛卡尔积，如 freqs × srcDepths -> 3 × 2 = 6 个分片
 *
 * @section shard_policy_usage 使用示例
 *
 * @code
 * // 解析分片策略
 * ShardStrategy strategy = ShardStrategyProcessor::ParseStrategies(
 *     {"frequency", "sourceDepth"},
 *     {"100,200,300", "10,20"},
 *     1);
 *
 * // 生成分片配置
 * auto shards = ShardStrategyProcessor::GenerateShards(strategy, baseConfig, 1);
 * // 结果：6 个分片配置
 * @endcode
 *
 * @see dcp::MasterService::SubmitJob
 */

#ifndef DCP_MASTER_STORE_SHARD_POLICY_H
#define DCP_MASTER_STORE_SHARD_POLICY_H

#include <string>
#include <vector>
#include <memory>
#include <nlohmann/json.hpp>

namespace dcp {

/**
 * @enum ShardType
 * @brief 分片类型枚举
 *
 * 定义支持的参数分片维度。
 */
enum class ShardType {
    kFrequency,      ///< 频率分片：按频率值拆分，单位 Hz
    kSourceDepth,    ///< 声源深度分片：按声源深度值拆分，单位 m
    kAngle,          ///< 方位角分片：按方位角值拆分，单位度
    kManual          ///< 手动分片：不拆分，使用用户指定的分片数
};

/**
 * @struct ShardStrategyItem
 * @brief 单个分片策略配置
 *
 * 描述一个维度的分片策略，包括类型和分片值。
 */
struct ShardStrategyItem {
    ShardType type;                 ///< 分片类型
    std::vector<double> values;     ///< 分片值数组，每个值对应一个分片
    int shardCount;                 ///< 分片数量，等于 values.size()

    /**
     * @brief 默认构造函数
     *
     * 初始化为手动分片模式，分片数为 0。
     */
    ShardStrategyItem() : type(ShardType::kManual), shardCount(0) {}
};

/**
 * @struct ShardStrategy
 * @brief 分片策略配置
 *
 * 支持多策略组合，生成笛卡尔积分片。
 *
 * @section shard_strategy_cartesian 笛卡尔积计算
 *
 * 当有多个策略时，总分片数为各策略分片数的乘积：
 * - 单策略：totalShardCount = strategies[0].shardCount
 * - 多策略：totalShardCount = strategies[0].shardCount × strategies[1].shardCount × ...
 *
 * 例如：frequency(3) × sourceDepth(2) × angle(2) = 12 个分片
 */
struct ShardStrategy {
    std::vector<ShardStrategyItem> strategies;  ///< 策略列表，支持多选组合
    int totalShardCount;                        ///< 总分片数量

    /**
     * @brief 默认构造函数
     *
     * 初始化总分为 1（不分片）。
     */
    ShardStrategy() : totalShardCount(1) {}

    /**
     * @brief 解析字符串格式的值数组
     *
     * 将逗号分隔的字符串转换为数值数组。
     *
     * @param rangeStr 格式: "value1,value2,value3"
     * @return 值数组，空字符串返回空数组
     *
     * @note 保持原始顺序，不排序去重
     */
    static std::vector<double> ParseBoundaries(const std::string& rangeStr);
};

/**
 * @struct ShardInfo
 * @brief 单个分片信息
 *
 * 描述一个分片的元数据，用于任务创建。
 */
struct ShardInfo {
    int shardIndex;                   ///< 分片索引 [0, shardCount-1]
    std::string taskId;               ///< 生成的 Task ID
    nlohmann::json shardConfig;       ///< 当前分片的配置 JSON
};

/**
 * @class ShardStrategyProcessor
 * @brief 分片策略处理器
 *
 * 负责根据策略类型生成不同的分片配置。
 * 采用静态方法设计，无需实例化。
 */
class ShardStrategyProcessor {
public:
    /**
     * @brief 根据策略类型生成分片配置
     *
     * 主入口函数，根据策略类型分发到具体的分片方法。
     *
     * @param strategy 分片策略
     * @param baseConfig 基础配置（JSON 格式）
     * @param shardCount 分片数量（手动分片模式使用）
     * @return 分片配置列表，每个元素为一个分片的完整配置
     */
    static std::vector<nlohmann::json> GenerateShards(
        const ShardStrategy& strategy,
        const nlohmann::json& baseConfig,
        int shardCount);

    /**
     * @brief 根据策略类型从请求字符串生成策略
     *
     * 解析单个策略维度。
     *
     * @param typeStr 类型字符串 ("frequency", "sourceDepth", "angle", "manual")
     * @param rangeStr 范围字符串 ("value1,value2,...")
     * @param shardCount 分片数量（手动模式使用）
     * @return 分片策略
     */
    static ShardStrategy ParseStrategy(
        const std::string& typeStr,
        const std::string& rangeStr,
        int shardCount);

    /**
     * @brief 根据多个策略类型生成策略列表
     *
     * 解析多个策略维度，生成笛卡尔积分片策略。
     *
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
     *
     * 每个频率值生成一个分片，修改配置中的 freq 字段。
     *
     * @param config 基础配置
     * @param freqValues 频率值数组 (Hz)
     * @return 分片后的配置列表（每个频率一个分片）
     */
    static std::vector<nlohmann::json> SplitByFrequency(
        const nlohmann::json& config,
        const std::vector<double>& freqValues);

    /**
     * @brief 按声源深度数组切片
     *
     * 每个深度值生成一个分片，修改配置中的 SrcDepth 字段。
     *
     * @param config 基础配置
     * @param depthValues 深度值数组 (m)
     * @return 分片后的配置列表（每个深度一个分片）
     */
    static std::vector<nlohmann::json> SplitBySourceDepth(
        const nlohmann::json& config,
        const std::vector<double>& depthValues);

    /**
     * @brief 按方位角数组切片
     *
     * 每个角度值生成一个分片，修改配置中的 angle/Angle 字段。
     *
     * @param config 基础配置
     * @param angleValues 角度值数组 (度)
     * @return 分片后的配置列表（每个角度一个分片）
     */
    static std::vector<nlohmann::json> SplitByAngle(
        const nlohmann::json& config,
        const std::vector<double>& angleValues);
};

/**
 * @brief 将 ShardType 转换为字符串
 *
 * 用于日志输出和调试。
 *
 * @param type 分片类型
 * @return 类型字符串（小写）
 */
std::string ShardTypeToString(ShardType type);

/**
 * @brief 将字符串转换为 ShardType
 *
 * 解析用户输入的策略类型。
 *
 * @param str 类型字符串（不区分大小写）
 * @return 分片类型，无法识别时返回 kManual
 */
ShardType StringToShardType(const std::string& str);

}  // namespace dcp

#endif  // DCP_MASTER_STORE_SHARD_POLICY_H
