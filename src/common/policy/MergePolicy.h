/**
 * @file MergePolicy.h
 * @brief 框架内置分片聚合策略枚举与 ResultMerger 实现
 *
 * 提供通用的分片结果聚合能力，与算法实现解耦。
 * Master 通过 AlgorithmRegistry 获取算法对应的 MergePolicy，
 * 再调用 ResultMerger::Merge 完成本地聚合，无需加载任何算法 .so 插件。
 *
 * 策略说明：
 * - CONCAT:     字符串直接拼接，适用于 bellhop _tlt.txt 等文本行序列
 * - JSON_ARRAY: 将各分片结果包装为 JSON 数组，适用于结构化 JSON 输出
 * - JSON_MERGE: 深度合并 JSON 对象（key 去重合并），适用于键值型输出
 * - NONE:       不聚合，保留各分片独立结果
 */

#ifndef DCP_COMMON_POLICY_MERGE_POLICY_H
#define DCP_COMMON_POLICY_MERGE_POLICY_H

#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace dcp {

/**
 * @enum MergePolicy
 * @brief 分片聚合策略
 */
enum class MergePolicy {
    CONCAT,      ///< 字符串直接拼接（如 bellhop _tlt.txt 文本块按 SrcDepth 顺序拼接）
    JSON_ARRAY,  ///< 各分片结果包装为 JSON 数组 {"jobId":..., "shards":[...]}
    JSON_MERGE,  ///< 深度合并 JSON 对象（key 冲突时后者覆盖前者）
    NONE,        ///< 不聚合，保留各分片独立文件
};

/**
 * @brief 将 MergePolicy 字符串表示转换为枚举
 * @param s "CONCAT" / "JSON_ARRAY" / "JSON_MERGE" / "NONE"
 * @return 对应的 MergePolicy，未识别时返回 JSON_ARRAY
 */
inline MergePolicy MergePolicyFromString(const std::string& s) {
    if (s == "CONCAT")     return MergePolicy::CONCAT;
    if (s == "JSON_ARRAY") return MergePolicy::JSON_ARRAY;
    if (s == "JSON_MERGE") return MergePolicy::JSON_MERGE;
    if (s == "NONE")       return MergePolicy::NONE;
    return MergePolicy::JSON_ARRAY;
}

/**
 * @brief 将 MergePolicy 枚举转换为字符串
 */
inline std::string MergePolicyToString(MergePolicy p) {
    switch (p) {
        case MergePolicy::CONCAT:     return "CONCAT";
        case MergePolicy::JSON_ARRAY: return "JSON_ARRAY";
        case MergePolicy::JSON_MERGE: return "JSON_MERGE";
        case MergePolicy::NONE:       return "NONE";
    }
    return "JSON_ARRAY";
}

/**
 * @class ResultMerger
 * @brief 框架内置分片结果聚合器
 *
 * 纯静态工具类，根据 MergePolicy 对多个分片结果字符串执行合并。
 * Master 本地调用，零网络开销，零算法依赖。
 */
class ResultMerger {
public:
    /**
     * @brief 聚合分片结果
     *
     * @param policy       聚合策略
     * @param shardResults 各分片结果字符串列表（按原始分片顺序排列）
     * @param merged       [out] 聚合后的结果字符串
     * @return true 聚合成功，false 策略为 NONE 或输入为空
     */
    static bool Merge(MergePolicy policy,
                      const std::vector<std::string>& shardResults,
                      std::string& merged);

private:
    static bool MergeConcat(const std::vector<std::string>& results, std::string& merged);
    static bool MergeJsonArray(const std::vector<std::string>& results, std::string& merged);
    static bool MergeJsonDeep(const std::vector<std::string>& results, std::string& merged);
};

}  // namespace dcp

#endif  // DCP_COMMON_POLICY_MERGE_POLICY_H
