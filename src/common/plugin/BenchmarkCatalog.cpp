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

        // 将所有字段存入 fields（id 除外），用于动态匹配
        for (auto it = m.begin(); it != m.end(); ++it) {
            const std::string& key = it.key();
            if (key == "id") continue;

            std::string value;
            if (it.value().is_string()) {
                value = it.value().get<std::string>();
            } else if (it.value().is_number()) {
                value = std::to_string(it.value().get<int>());
            } else if (it.value().is_array() && !it.value().empty()) {
                // 数组取首元素（如 theory: ["RAYS"] → "RAYS"）
                if (it.value()[0].is_string()) {
                    value = it.value()[0].get<std::string>();
                } else {
                    value = it.value()[0].dump();
                }
            } else {
                value = it.value().dump();
            }
            model.fields[key] = value;
        }

        // 向后兼容：typed fields 从 fields map 取值
        auto getField = [&](const std::string& key) -> std::string {
            auto it = model.fields.find(key);
            return it != model.fields.end() ? it->second : "";
        };
        model.name = getField("name");
        model.modelVersion = getField("model_version");
        model.functionType = getField("function_type");
        model.theory = getField("theory");
        model.institution = getField("institution");
        model.operatingSystem = getField("operating_system");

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

namespace {

/**
 * @brief 从 model_info.json 中提取指定字段的字符串值
 *
 * 处理类型差异：字符串直接返回，数组取首元素，数值/布尔转为字符串。
 *
 * @param json  model_info.json 解析后的 JSON object
 * @param key  字段名
 * @return 字段的字符串表示，不存在返回空字符串
 */
std::string ExtractFieldValue(const nlohmann::json& json, const std::string& key) {
    if (!json.contains(key)) {
        return "";
    }
    const auto& val = json[key];
    if (val.is_string()) {
        return val.get<std::string>();
    }
    if (val.is_array() && !val.empty()) {
        // 数组取首元素（如 theory: ["RAYS"] → "RAYS"）
        if (val[0].is_string()) {
            return val[0].get<std::string>();
        }
        return val[0].dump();
    }
    if (val.is_number()) {
        return std::to_string(val.get<int>());
    }
    if (val.is_boolean()) {
        return val.get<bool>() ? "true" : "false";
    }
    return val.dump();
}

/**
 * @brief 动态字段匹配：遍历 catalog model 的 fields，与 model_info.json 同名字段逐一比对
 *
 * @param model        catalog 中的 model 条目
 * @param modelJson    model_info.json 解析后的 JSON object
 * @return true 所有字段均匹配
 */
bool DynamicMatchModel(const BenchmarkModel& model, const nlohmann::json& modelJson) {
    for (const auto& [key, expectedValue] : model.fields) {
        std::string actualValue = ExtractFieldValue(modelJson, key);
        // 兜底：model_info.json 中可能用 "version" 代替 "model_version"
        if (actualValue.empty() && key == "model_version") {
            actualValue = ExtractFieldValue(modelJson, "version");
        }
        if (actualValue != expectedValue) {
            return false;
        }
    }
    return true;
}

}  // namespace

void ResolveBenchmarkModels(const BenchmarkCatalog& catalog,
                            const std::vector<PluginZipMeta>& zipMetas,
                            std::unordered_map<std::string, int>* pluginIdToCatalogId)
{
    if (!pluginIdToCatalogId) return;

    int resolvedCount = 0;

    for (const auto& model : catalog.models) {
        if (model.id < 0 || model.fields.empty()) continue;

        for (const auto& zip : zipMetas) {
            nlohmann::json zipJson;
            try {
                zipJson = nlohmann::json::parse(zip.modelInfoJson);
            } catch (const std::exception&) {
                continue;
            }

            if (DynamicMatchModel(model, zipJson)) {
                (*pluginIdToCatalogId)[zip.pluginId] = model.id;
                resolvedCount++;
                INFOLOG("BenchmarkCatalog: resolved plugin_id=%s → catalog id=%d"
                        " (fields=%zu)",
                        zip.pluginId.c_str(), model.id, model.fields.size());
                break;
            }
        }
    }

    INFOLOG("BenchmarkCatalog: resolved %d/%zu models from %s",
            resolvedCount, catalog.models.size(), catalog.sourceFile.c_str());
}

int MatchSingleModel(const BenchmarkCatalog& catalog, const std::string& modelInfoJson)
{
    nlohmann::json modelJson;
    try {
        modelJson = nlohmann::json::parse(modelInfoJson);
    } catch (const std::exception&) {
        return -1;
    }

    for (const auto& model : catalog.models) {
        if (model.id < 0 || model.fields.empty()) continue;

        if (DynamicMatchModel(model, modelJson)) {
            INFOLOG("BenchmarkCatalog: matched '%s' → catalog id=%d"
                    " (catalog=%s, fields=%zu)",
                    model.name.c_str(), model.id, catalog.sourceFile.c_str(),
                    model.fields.size());
            return model.id;
        }
    }
    return -1;
}

}  // namespace dcp
