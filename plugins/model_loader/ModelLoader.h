/**
 * @file ModelLoader.h
 * @brief ZIP 插件模型解析 — model_info.json → manifest、model_id(SHA256)、catalog 匹配
 *
 * model_loader.so（ZIP wrapper）专用：GenericDylibPlugin::Initialize 调用本模块完成
 * ZIP 注册数据计算。框架宿主不持有此逻辑（路线 A：ZIP 机制归 model_loader）。
 *
 * 零 brpc：日志走 plugin/PluginLog.h（spdlog），不依赖 dcp_common / utils/log.h。
 */

#ifndef DCP_PLUGIN_MODEL_MANAGER_LOADER_MODEL_LOADER_H
#define DCP_PLUGIN_MODEL_MANAGER_LOADER_MODEL_LOADER_H

#include <string>
#include <unordered_map>
#include <vector>

#include <nlohmann/json.hpp>

#include "plugin/PluginManifest.h"

namespace dcp {

// ===== catalog 数据结构 =====

/// 一条基准评测记录（catalog JSON datas[] 中的一项）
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

/// catalog JSON models[] 的单个条目（id 之外字段存入 fields，用于动态匹配）
struct BenchmarkModel
{
    int id = -1;
    std::unordered_map<std::string, std::string> fields;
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

// ===== model_info.json → PluginManifest =====

/// 从 name 字段推导 pluginId（CamelCase → snake_case）
std::string DerivePluginId(const std::string& name);

/// 从 function 名推导算法名（pluginId + "-" + suffix）
std::string DeriveAlgorithmFromFunction(const std::string& func, const std::string& pluginId);

/// 从已解析的 model_info.json JSON 对象填充 PluginManifest 字段
bool BuildManifestFromModelJson(const nlohmann::json& j,
                                PluginManifest* manifest,
                                std::string* error);

/// 从 modelInfoDir/model_info.json 构建 PluginManifest（含 pluginBaseDir）
bool BuildManifestFromModelJson(const std::string& modelInfoDir,
                                PluginManifest* manifest,
                                std::string* error);

// ===== model_id（SHA256[:12]） =====

/// 计算 model_info.json 的 model_id（SHA256 前 12 hex 位）
std::string ComputeModelId(const std::string& jsonStr);

// ===== catalog 匹配 =====

/// 解析 catalog JSON 文件（PROPOGATION.json / REVERBERATION.json）
bool ParseBenchmarkCatalog(const std::string& jsonPath, BenchmarkCatalog* catalog);

/// 动态字段匹配，将 model_info.json 关联到 catalog 条目；未匹配返回 -1
int MatchSingleModel(const BenchmarkCatalog& catalog, const std::string& modelInfoJson);

/// 从 dcp.yaml 的 plugin.catalog_path 查找 catalog JSON 文件路径
std::string FindCatalogFile(const std::string& configPath);

}  // namespace dcp

#endif  // DCP_PLUGIN_MODEL_MANAGER_LOADER_MODEL_LOADER_H
