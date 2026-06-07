/**
 * @file BenchmarkCatalog.cpp
 * @brief 插件基准评测目录解析实现
 */

#include "BenchmarkCatalog.h"

#include <fstream>
#include <unordered_map>

#include <nlohmann/json.hpp>

#include "PluginUtils.h"
#include "utils/log.h"

namespace dcp {

bool ParseBenchmarkCatalog(const std::string& jsonPath, BenchmarkCatalog* catalog)
{
    if (!catalog) return false;

    std::ifstream ifs(jsonPath);
    if (!ifs.is_open()) {
        ERRLOG("BenchmarkCatalog: failed to open %s", jsonPath.c_str());
        return false;
    }

    nlohmann::json j;
    try {
        ifs >> j;
    } catch (const std::exception& e) {
        ERRLOG("BenchmarkCatalog: invalid JSON in %s: %s", jsonPath.c_str(), e.what());
        return false;
    }

    catalog->sourceFile = jsonPath.substr(jsonPath.rfind('/') + 1);

    // 解析 freqs
    if (j.contains("freqs") && j["freqs"].is_array()) {
        for (const auto& v : j["freqs"]) {
            catalog->freqs.push_back(v.get<int>());
        }
    }

    // 解析 bathy_depths
    if (j.contains("bathy_depths") && j["bathy_depths"].is_array()) {
        for (const auto& v : j["bathy_depths"]) {
            catalog->bathyDepths.push_back(v.get<int>());
        }
    }

    // 解析 models[] → BenchmarkModel
    if (!j.contains("models") || !j["models"].is_array()) {
        ERRLOG("BenchmarkCatalog: missing 'models' array in %s", jsonPath.c_str());
        return false;
    }

    for (const auto& m : j["models"]) {
        BenchmarkModel model;
        // catalog JSON 中 id 为字符串（如 "5"），转为 int
        std::string idStr = m.value("id", "");
        try {
            model.id = std::stoi(idStr);
        } catch (const std::exception&) {
            model.id = -1;
        }
        model.name = m.value("name", "");
        model.modelVersion = m.value("model_version", "");
        model.functionType = m.value("function_type", "");
        model.theory = m.value("theory", "");
        model.institution = m.value("institution", "");
        model.operatingSystem = m.value("operating_system", "");
        catalog->models.push_back(std::move(model));
    }

    if (catalog->models.empty()) {
        ERRLOG("BenchmarkCatalog: empty models in %s", jsonPath.c_str());
        return false;
    }

    catalog->functionType = catalog->models[0].functionType;

    // 解析 datas[] → 归入对应 BenchmarkModel.entries（datas[].model_id → models[].id）
    if (j.contains("datas") && j["datas"].is_array()) {
        // 构建 id → index 映射
        std::unordered_map<int, size_t> idToIndex;
        for (size_t i = 0; i < catalog->models.size(); ++i) {
            if (catalog->models[i].id >= 0) {
                idToIndex[catalog->models[i].id] = i;
            }
        }

        for (const auto& d : j["datas"]) {
            std::string refIdStr = d.value("model_id", "");
            int refId = -1;
            try {
                refId = std::stoi(refIdStr);
            } catch (const std::exception&) {
                WARNLOG("BenchmarkCatalog: datas entry has invalid model_id=%s", refIdStr.c_str());
                continue;
            }
            auto it = idToIndex.find(refId);
            if (it == idToIndex.end()) {
                WARNLOG("BenchmarkCatalog: datas entry references unknown model_id=%d", refId);
                continue;
            }

            BenchmarkEntry entry;
            entry.type = d.value("type", "");
            entry.freq = d.value("freq", 0);
            entry.bathyDepth = d.value("bathy_depth", 0);
            entry.stabilityScore = d.value("stability_score", 0.0);
            entry.parallelScore = d.value("parallel_score", 0.0);
            entry.efficiencyScore = d.value("efficiency_score", 0.0);
            entry.precisionScore = d.value("precision_score", 0.0);
            entry.totalScore = d.value("total_score", 0.0);
            catalog->models[it->second].entries.push_back(std::move(entry));
        }
    }

    INFOLOG("BenchmarkCatalog: loaded %s — %zu models, %zu freqs, %zu depths",
            catalog->sourceFile.c_str(), catalog->models.size(),
            catalog->freqs.size(), catalog->bathyDepths.size());
    return true;
}

void ResolveBenchmarkModels(const BenchmarkCatalog& catalog,
                            const std::vector<PluginZipMeta>& zipMetas,
                            std::unordered_map<std::string, int>* pluginIdToCatalogId)
{
    if (!pluginIdToCatalogId) return;

    int resolvedCount = 0;

    for (const auto& model : catalog.models) {
        if (model.id < 0) continue;  // 无效 id，跳过

        for (const auto& zip : zipMetas) {
            // 解析 ZIP 的 model_info.json 取 6 个匹配字段
            nlohmann::json zipJson;
            try {
                zipJson = nlohmann::json::parse(zip.modelInfoJson);
            } catch (const std::exception&) {
                continue;
            }

            // 提取 ZIP 侧的 6 字段
            std::string zipName = zipJson.value("name", "");
            std::string zipModelVersion = zipJson.value("model_version",
                                            zipJson.value("version", ""));
            std::string zipFunctionType = zipJson.value("function_type", "");
            // theory 可能是 string 或 array
            std::string zipTheory;
            if (zipJson.contains("theory")) {
                if (zipJson["theory"].is_array() && !zipJson["theory"].empty()) {
                    zipTheory = zipJson["theory"][0].get<std::string>();
                } else if (zipJson["theory"].is_string()) {
                    zipTheory = zipJson["theory"].get<std::string>();
                }
            }
            std::string zipInstitution = zipJson.value("institution", "");
            std::string zipOs = zipJson.value("operating_system", "");

            // 6 字段联合匹配
            if (model.name == zipName &&
                model.modelVersion == zipModelVersion &&
                model.functionType == zipFunctionType &&
                model.theory == zipTheory &&
                model.institution == zipInstitution &&
                model.operatingSystem == zipOs) {
                (*pluginIdToCatalogId)[zip.pluginId] = model.id;
                resolvedCount++;
                INFOLOG("BenchmarkCatalog: resolved plugin_id=%s → catalog id=%d (name=%s)",
                        zip.pluginId.c_str(), model.id, model.name.c_str());
                break;  // 每个 catalog model 只匹配一个 ZIP
            }
        }
    }

    INFOLOG("BenchmarkCatalog: resolved %d/%zu models from %s",
            resolvedCount, catalog.models.size(), catalog.sourceFile.c_str());
}

int MatchSingleModel(const BenchmarkCatalog& catalog, const std::string& modelInfoJson)
{
    nlohmann::json zipJson;
    try {
        zipJson = nlohmann::json::parse(modelInfoJson);
    } catch (const std::exception&) {
        return -1;
    }

    // 提取 6 个匹配字段
    std::string zipName = zipJson.value("name", "");
    std::string zipModelVersion = zipJson.value("model_version",
                                    zipJson.value("version", ""));
    std::string zipFunctionType = zipJson.value("function_type", "");
    std::string zipTheory;
    if (zipJson.contains("theory")) {
        if (zipJson["theory"].is_array() && !zipJson["theory"].empty()) {
            zipTheory = zipJson["theory"][0].get<std::string>();
        } else if (zipJson["theory"].is_string()) {
            zipTheory = zipJson["theory"].get<std::string>();
        }
    }
    std::string zipInstitution = zipJson.value("institution", "");
    std::string zipOs = zipJson.value("operating_system", "");

    for (const auto& model : catalog.models) {
        if (model.id < 0) continue;
        if (model.name == zipName &&
            model.modelVersion == zipModelVersion &&
            model.functionType == zipFunctionType &&
            model.theory == zipTheory &&
            model.institution == zipInstitution &&
            model.operatingSystem == zipOs) {
            INFOLOG("BenchmarkCatalog: matched model '%s' → catalog id=%d (catalog=%s)",
                    zipName.c_str(), model.id, catalog.sourceFile.c_str());
            return model.id;
        }
    }
    return -1;
}

}  // namespace dcp
