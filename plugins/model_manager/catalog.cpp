/**
 * @file catalog.cpp
 * @brief ZIP 插件 catalog 匹配实现
 */

#include "catalog.h"

#include <filesystem>
#include <fstream>
#include <stdexcept>

#include <nlohmann/json.hpp>
#include <yaml-cpp/yaml.h>

#include "loader_log.h"

namespace fs = std::filesystem;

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

    if (j.contains("freqs") && j["freqs"].is_array()) {
        for (const auto& v : j["freqs"]) {
            catalog->freqs.push_back(v.get<int>());
        }
    }

    if (j.contains("bathy_depths") && j["bathy_depths"].is_array()) {
        for (const auto& v : j["bathy_depths"]) {
            catalog->bathyDepths.push_back(v.get<int>());
        }
    }

    if (!j.contains("models") || !j["models"].is_array()) {
        ERRLOG("BenchmarkCatalog: missing 'models' array in %s", jsonPath.c_str());
        return false;
    }

    for (const auto& m : j["models"]) {
        BenchmarkModel model;
        std::string idStr = m.value("id", "");
        try {
            model.id = std::stoi(idStr);
        } catch (const std::exception&) {
            model.id = -1;
        }

        for (auto it = m.begin(); it != m.end(); ++it) {
            const std::string& key = it.key();
            if (key == "id") continue;

            std::string value;
            if (it.value().is_string()) {
                value = it.value().get<std::string>();
            } else if (it.value().is_number()) {
                value = std::to_string(it.value().get<int>());
            } else if (it.value().is_array() && !it.value().empty()) {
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

        catalog->models.push_back(std::move(model));
    }

    if (catalog->models.empty()) {
        ERRLOG("BenchmarkCatalog: empty models in %s", jsonPath.c_str());
        return false;
    }

    if (j.contains("datas") && j["datas"].is_array()) {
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

std::string ExtractFieldValue(const nlohmann::json& json, const std::string& key)
{
    if (!json.contains(key)) {
        return "";
    }
    const auto& val = json[key];
    if (val.is_string()) {
        return val.get<std::string>();
    }
    if (val.is_array() && !val.empty()) {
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

bool DynamicMatchModel(const BenchmarkModel& model, const nlohmann::json& modelJson)
{
    for (const auto& kv : model.fields) {
        const std::string& key = kv.first;
        const std::string& expectedValue = kv.second;
        std::string actualValue = ExtractFieldValue(modelJson, key);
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
            INFOLOG("BenchmarkCatalog: matched → catalog id=%d (catalog=%s)",
                    model.id, catalog.sourceFile.c_str());
            return model.id;
        }
    }
    return -1;
}

std::string FindCatalogFile(const std::string& configPath)
{
    try {
        YAML::Node config = YAML::LoadFile(configPath);
        if (config["plugin"] && config["plugin"]["catalog_path"]) {
            std::string catalogPath = config["plugin"]["catalog_path"].as<std::string>();
            if (catalogPath.empty()) return "";

            if (catalogPath[0] != '/') {
                std::string configDir = fs::path(configPath).parent_path().string();
                catalogPath = configDir + "/" + catalogPath;
            }

            if (fs::exists(catalogPath)) {
                INFOLOG("[Catalog] Using catalog: %s", catalogPath.c_str());
                return catalogPath;
            }
            WARNLOG("[Catalog] catalog not found: %s", catalogPath.c_str());
        }
    } catch (const YAML::Exception&) {
        // 配置解析失败，静默跳过
    }
    return "";
}

}  // namespace dcp
