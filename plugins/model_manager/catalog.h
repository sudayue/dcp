/**
 * @file catalog.h
 * @brief ZIP 插件的 catalog 匹配
 *
 * 解析 benchmark catalog JSON（PROPOGATION.json 等），将 model_info.json 关联到 catalog id。
 * 供 model_manager.so 在 Initialize() 计算自注册的 catalog id。框架侧不再持有 catalog 逻辑。
 */

#ifndef DCP_PLUGIN_MODEL_MANAGER_CATALOG_H
#define DCP_PLUGIN_MODEL_MANAGER_CATALOG_H

#include <string>
#include <unordered_map>
#include <vector>

namespace dcp {

/// 一条基准评测记录（datas[] 中的一项）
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

/// catalog JSON 中 models[] 的单个条目
struct BenchmarkModel
{
    int id = -1;
    std::unordered_map<std::string, std::string> fields;  ///< id 之外的字段，用于动态匹配
    std::vector<BenchmarkEntry> entries;
};

/// catalog JSON 文件整体
struct BenchmarkCatalog
{
    std::string sourceFile;
    std::vector<int> freqs;
    std::vector<int> bathyDepths;
    std::vector<BenchmarkModel> models;
};

/**
 * @brief 解析 catalog JSON 文件
 * @return true 成功
 */
bool ParseBenchmarkCatalog(const std::string& jsonPath, BenchmarkCatalog* catalog);

/**
 * @brief 动态字段匹配，将单个 model_info.json 关联到 catalog 条目
 * @return 匹配到的 catalog id，未匹配返回 -1
 */
int MatchSingleModel(const BenchmarkCatalog& catalog, const std::string& modelInfoJson);

/**
 * @brief 从 dcp.yaml 查找 catalog JSON 文件路径
 *
 * 读取 dcp.yaml 的 plugin.catalog_path（相对路径以 dcp.yaml 所在目录为基准）。
 * 支持绝对路径（向后兼容）。
 *
 * @param configPath dcp.yaml 路径
 * @return catalog JSON 绝对路径，未找到返回空字符串
 */
std::string FindCatalogFile(const std::string& configPath);

}  // namespace dcp

#endif  // DCP_PLUGIN_MODEL_MANAGER_CATALOG_H
