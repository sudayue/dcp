/**
 * @file BenchmarkCatalog.h
 * @brief 插件基准评测目录 — PROPOGATION.json / REVERBERATION.json 等
 *
 * 从 plugin_zips/ 下 *.json 文件解析模型目录，通过 6 字段联合匹配关联到 ZIP 插件。
 * 匹配到的 catalog id 存入 PluginMetaStore，供调度层按 id 路由。
 */

#ifndef DCP_COMMON_PLUGIN_BENCHMARK_CATALOG_H
#define DCP_COMMON_PLUGIN_BENCHMARK_CATALOG_H

#include <string>
#include <unordered_map>
#include <vector>

namespace dcp {

/**
 * @brief 一条基准评测记录（datas[] 中的一项）
 */
struct BenchmarkEntry
{
    std::string type;           // "prec" | "time"
    int freq = 0;
    int bathyDepth = 0;
    double stabilityScore = 0;
    double parallelScore = 0;
    double efficiencyScore = 0;
    double precisionScore = 0;
    double totalScore = 0;
};

/**
 * @brief catalog JSON 中 models[] 的单个条目
 *
 * 解析时将 id 之外的所有字段存入 fields（key → 字符串值），
 * 匹配时动态遍历 fields 与 model_info.json 比对，不再硬编码字段名。
 */
struct BenchmarkModel
{
    int id = -1;                ///< catalog JSON models[].id（如 "5" → 5）
    std::string name;           ///< 模型名（取自 fields["name"]，向后兼容）
    std::string modelVersion;   ///< 模型版本（取自 fields["model_version"]）
    std::string functionType;   ///< 如 "PROPOGATION" / "REVERBERATION"
    std::string theory;         ///< 如 "RAYS" / "NORMAL_MODES"
    std::string institution;    ///< 机构
    std::string operatingSystem;///< 操作系统

    /// catalog 原始字段（id 除外），用于动态匹配 model_info.json
    /// key: catalog JSON 中的字段名（如 "name", "model_version", "function_type"）
    /// value: 字段的字符串表示（数值/数组均转为字符串）
    std::unordered_map<std::string, std::string> fields;

    std::vector<BenchmarkEntry> entries; ///< 该模型的评测数据
};

/**
 * @brief catalog JSON 文件整体
 */
struct BenchmarkCatalog
{
    std::string sourceFile;             ///< 如 "PROPOGATION.json"
    std::string functionType;           ///< 从首个 model 提取
    std::vector<int> freqs;
    std::vector<int> bathyDepths;
    std::vector<BenchmarkModel> models;
};

/**
 * @brief 解析 catalog JSON 文件（PROPOGATION.json / REVERBERATION.json）
 *
 * @param jsonPath 文件路径
 * @param[out] catalog 解析结果
 * @return true 成功
 */
bool ParseBenchmarkCatalog(const std::string& jsonPath, BenchmarkCatalog* catalog);

/**
 * @brief 动态字段匹配，将 catalog model 关联到 ZIP 插件
 *
 * 遍历 catalog.models[] 中每个模型的 fields（id 除外），
 * 与 ZIP model_info.json 的同名字段逐一比对，全部一致则匹配成功。
 * 字段名由 catalog JSON 动态决定，不硬编码。
 *
 * @param catalog  解析后的 catalog
 * @param zipMetas ZIP 插件元数据列表（已有 pluginId）
 * @param[out] pluginIdToCatalogId  映射表：pluginId (SHA256) → catalog id (int)
 */
void ResolveBenchmarkModels(const BenchmarkCatalog& catalog,
                            const std::vector<struct PluginZipMeta>& zipMetas,
                            std::unordered_map<std::string, int>* pluginIdToCatalogId);

/**
 * @brief 动态字段匹配，将单个 model_info.json 关联到 catalog 条目
 *
 * 在 PluginHost 侧调用：PluginHost 已有 model_info.json + catalog JSON。
 * 匹配规则：遍历 catalog model 的 fields（id 除外），在 model_info.json
 * 中查找同名字段并比对值。字段名由 catalog JSON 决定，不硬编码。
 *
 * @param catalog       解析后的 catalog
 * @param modelInfoJson model_info.json 原文（JSON 字符串）
 * @return 匹配到的 catalog id，未匹配返回 -1
 */
int MatchSingleModel(const BenchmarkCatalog& catalog, const std::string& modelInfoJson);

}  // namespace dcp

#endif  // DCP_COMMON_PLUGIN_BENCHMARK_CATALOG_H
