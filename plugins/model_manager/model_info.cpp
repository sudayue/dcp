/**
 * @file model_info.cpp
 * @brief 从 model_info.json 构建 PluginManifest 实现
 */

#include "model_info.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <regex>

#include "plugin/PluginConstants.h"
#include "loader_log.h"

namespace fs = std::filesystem;

namespace dcp {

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
        INFOLOG("[BuildManifestFromModelJson] calc_func_signature: raw='%s' -> active=%s "
                "(pluginId=%s calcFunctionName=%s)",
                sigStr.c_str(),
                (manifest->calcFuncSignature == CalcFuncSignature::kCstr) ? "cstr" : "string_ref",
                manifest->pluginId.c_str(),
                manifest->calcFunctionName.c_str());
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

}  // namespace dcp
