/**
 * @file ModelLoader.cpp
 * @brief ZIP 插件模型解析实现（model_info.json → manifest / model_id / catalog）
 */

#include "ModelLoader.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <regex>

#include <nlohmann/json.hpp>
#include <openssl/sha.h>
#include <yaml-cpp/yaml.h>

#include "plugin/PluginConstants.h"
#include "plugin/PluginLog.h"

namespace fs = std::filesystem;

namespace dcp {

// ===== model_info.json → PluginManifest =====

std::string DerivePluginId(const std::string& name)
{
    if (name.empty()) return name;

    std::string r = name;

    // CamelCase → snake_case（与 CMake 端 dcp_name_to_plugin_id 等价）
    r = std::regex_replace(r, std::regex("([a-z])([A-Z])"), "$1_$2");
    r = std::regex_replace(r, std::regex("([A-Z]+)([A-Z][a-z])"), "$1_$2");

    std::transform(r.begin(), r.end(), r.begin(),
                   [](unsigned char c) { return std::tolower(c); });

    r = std::regex_replace(r, std::regex("[^a-z0-9]+"), "_");
    r = std::regex_replace(r, std::regex("^_|_$"), "");

    return r.empty() ? name : r;
}

std::string DeriveAlgorithmFromFunction(const std::string& func, const std::string& pluginId)
{
    auto pos = func.rfind('_');
    std::string suffix = (pos != std::string::npos) ? func.substr(pos + 1) : func;
    for (auto& c : suffix) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return pluginId + "-" + suffix;
}

namespace {

/// 算法名列表规范化：去空、排序、去重（自包含，不依赖 dcp_plugin_common）
std::vector<std::string> NormalizeAlgoList(std::vector<std::string> algorithms)
{
    std::vector<std::string> normalized;
    normalized.reserve(algorithms.size());
    for (auto& a : algorithms) {
        if (!a.empty()) normalized.push_back(std::move(a));
    }
    std::sort(normalized.begin(), normalized.end());
    normalized.erase(std::unique(normalized.begin(), normalized.end()), normalized.end());
    return normalized;
}

}  // namespace

bool BuildManifestFromModelJson(const nlohmann::json& j,
                                PluginManifest* manifest,
                                std::string* error)
{
    if (manifest == nullptr || error == nullptr) return false;

    // 必填字段：name → pluginId（CamelCase → snake_case）
    std::string rawName = j.value("name", "");
    if (rawName.empty()) {
        *error = "model_info.json missing 'name' field";
        return false;
    }
    manifest->pluginId = DerivePluginId(rawName);

    // 版本号：去除前导 V/v 前缀（V1.0 → 1.0）
    std::string version = j.value("version", "1.0");
    if (!version.empty() && (version[0] == 'V' || version[0] == 'v'))
        version = version.substr(1);
    manifest->pluginVersion = version;

    manifest->displayName = j.value("institution", rawName);

    // function 数组 → 算法名
    manifest->algorithms.clear();
    if (j.contains("function") && j["function"].is_array()) {
        for (const auto& func : j["function"]) {
            manifest->algorithms.push_back(
                DeriveAlgorithmFromFunction(func.get<std::string>(), manifest->pluginId));
        }
    }
    if (manifest->algorithms.empty())
        manifest->algorithms.push_back(manifest->pluginId);

    manifest->library = j.value("dynamic_link_lib_name", "");
    manifest->calcFunctionName = j.value("calc_function_name", "");
    manifest->envScript = j.value("env_script", "");

    // 调用约定（默认 string_ref，宽松语义：未知值/缺失静默回落 string_ref）
    {
        std::string sigStr = j.value("calc_func_signature", "string_ref");
        manifest->calcFuncSignature =
            (sigStr == "cstr") ? CalcFuncSignature::kCstr : CalcFuncSignature::kStringRef;
        INFOLOG("[ModelLoader] calc_func_signature: raw='%s' -> active=%s (pluginId=%s calcFunctionName=%s)",
                sigStr.c_str(),
                (manifest->calcFuncSignature == CalcFuncSignature::kCstr) ? "cstr" : "string_ref",
                manifest->pluginId.c_str(), manifest->calcFunctionName.c_str());
    }

    manifest->protocolVersion = kPluginProtocolVersion;
    manifest->defaultTimeoutMs = kDefaultPluginTimeoutMs;
    manifest->enabled = true;
    manifest->numThreads = 4;
    manifest->maxResultSizeMb = 0;

    manifest->algorithms = NormalizeAlgoList(std::move(manifest->algorithms));
    return true;
}

bool BuildManifestFromModelJson(const std::string& modelInfoDir,
                                PluginManifest* manifest,
                                std::string* error)
{
    if (manifest == nullptr || error == nullptr) return false;

    fs::path dir(modelInfoDir);
    fs::path jsonPath = dir / "model_info.json";
    if (!fs::exists(jsonPath)) {
        *error = "model_info.json not found in " + modelInfoDir;
        return false;
    }

    std::ifstream ifs(jsonPath.string());
    if (!ifs.is_open()) {
        *error = "failed to open model_info.json";
        return false;
    }

    nlohmann::json j;
    try {
        ifs >> j;
    } catch (const std::exception& e) {
        *error = std::string("invalid model_info.json: ") + e.what();
        return false;
    }

    if (!BuildManifestFromModelJson(j, manifest, error)) {
        return false;
    }

    std::error_code ec;
    manifest->pluginBaseDir = fs::canonical(dir, ec).string();
    if (ec) {
        manifest->pluginBaseDir = fs::absolute(dir).string();
    }
    return true;
}

// ===== model_id（SHA256[:12]） =====

std::string ComputeModelId(const std::string& jsonStr)
{
    unsigned char hash[SHA256_DIGEST_LENGTH];
    SHA256(reinterpret_cast<const unsigned char*>(jsonStr.data()), jsonStr.size(), hash);

    char modelId[32];
    for (int i = 0; i < 6; ++i) {  // 前 12 hex 位（6 字节）
        snprintf(modelId + i * 2, 3, "%02x", hash[i]);
    }
    modelId[12] = '\0';
    return modelId;
}

// ===== catalog 匹配 =====

bool ParseBenchmarkCatalog(const std::string& jsonPath, BenchmarkCatalog* catalog)
{
    if (!catalog) return false;

    std::ifstream ifs(jsonPath);
    if (!ifs.is_open()) {
        ERRLOG("[ModelLoader] BenchmarkCatalog: failed to open %s", jsonPath.c_str());
        return false;
    }

    nlohmann::json j;
    try {
        ifs >> j;
    } catch (const std::exception& e) {
        ERRLOG("[ModelLoader] BenchmarkCatalog: invalid JSON in %s: %s", jsonPath.c_str(), e.what());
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
        ERRLOG("[ModelLoader] BenchmarkCatalog: missing 'models' array in %s", jsonPath.c_str());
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
        ERRLOG("[ModelLoader] BenchmarkCatalog: empty models in %s", jsonPath.c_str());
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
                WARNLOG("[ModelLoader] BenchmarkCatalog: datas entry has invalid model_id=%s", refIdStr.c_str());
                continue;
            }
            auto it = idToIndex.find(refId);
            if (it == idToIndex.end()) {
                WARNLOG("[ModelLoader] BenchmarkCatalog: datas entry references unknown model_id=%d", refId);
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

    INFOLOG("[ModelLoader] BenchmarkCatalog: loaded %s — %zu models, %zu freqs, %zu depths",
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
            INFOLOG("[ModelLoader] BenchmarkCatalog: matched → catalog id=%d (catalog=%s)",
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
                INFOLOG("[ModelLoader] Using catalog: %s", catalogPath.c_str());
                return catalogPath;
            }
            WARNLOG("[ModelLoader] catalog not found: %s", catalogPath.c_str());
        }
    } catch (const YAML::Exception&) {
        // 配置解析失败，静默跳过
    }
    return "";
}

}  // namespace dcp
