/**
 * @file PluginManifest.cpp
 * @brief 插件包 manifest 解析实现
 *
 * ParseManifest 负责 YAML 必填项与类型；LoadPluginManifest 额外解析绝对路径并校验 entry 存在。
 * BuildManifestFromModelJson 在不依赖 plugin.yaml 时从 model_info.json 构建 manifest。
 */

#include "PluginManifest.h"

#include <algorithm>
#include "compat/FilesystemCompat.h"
#include <fstream>

#include <nlohmann/json.hpp>
#include <yaml-cpp/yaml.h>

#include "plugin/PluginConstants.h"
#include "plugin/PluginUtils.h"
#include "utils/log.h"

namespace dcp {
namespace {

/// 解析算法入口函数调用约定（严格）：'cstr' → kCstr，'string_ref'/空 → kStringRef，其它报错。
/// 仅 plugin.yaml 路径使用；model_info.json 路径为向后兼容采用宽松语义，不调用此函数。
bool ParseCalcFuncSignature(const std::string& sig, PluginManifest* manifest, std::string* error) {
    if (sig == "cstr") {
        manifest->calcFuncSignature = CalcFuncSignature::kCstr;
        return true;
    }
    if (sig == "string_ref" || sig.empty()) {
        manifest->calcFuncSignature = CalcFuncSignature::kStringRef;
        return true;
    }
    *error = std::string("unknown calc_func_signature: ") + sig +
             " (expected 'string_ref' or 'cstr')";
    return false;
}

/// 解析必填字符串字段：plugin_id, plugin_version, display_name
bool ParseRequiredFields(const YAML::Node& root, PluginManifest* manifest, std::string* error) {
    auto requireString = [&](const char* key, std::string* out) -> bool {
        if (!root[key] || !root[key].IsScalar()) {
            *error = std::string("missing or invalid field: ") + key;
            return false;
        }
        *out = root[key].as<std::string>();
        return !out->empty();
    };

    if (!requireString("plugin_id", &manifest->pluginId) ||
        !requireString("plugin_version", &manifest->pluginVersion) ||
        !requireString("display_name", &manifest->displayName)) {
        if (error->empty()) {
            *error = "required manifest field is empty";
        }
        return false;
    }
    return true;
}

/// 解析 entry 和 library（至少提供一个）
bool ParseEntryAndLibrary(const YAML::Node& root, PluginManifest* manifest, std::string* error) {
    bool hasEntry = root["entry"] && root["entry"].IsScalar();
    bool hasLibrary = root["library"] && root["library"].IsScalar();
    if (!hasEntry && !hasLibrary) {
        *error = "at least one of 'entry' or 'library' is required";
        return false;
    }
    if (hasEntry) {
        manifest->entry = root["entry"].as<std::string>();
    }
    if (hasLibrary) {
        manifest->library = root["library"].as<std::string>();
    }
    return true;
}

/// 解析 protocol_version（必填整数）
bool ParseProtocolVersion(const YAML::Node& root, PluginManifest* manifest, std::string* error) {
    if (!root["protocol_version"] || !root["protocol_version"].IsScalar()) {
        *error = "missing or invalid field: protocol_version";
        return false;
    }
    try {
        manifest->protocolVersion = root["protocol_version"].as<int>();
    } catch (const YAML::Exception& ex) {
        *error = std::string("protocol_version conversion failed: ") + ex.what();
        return false;
    }
    return true;
}

/// 解析 algorithms 列表（必填非空）
bool ParseAlgorithms(const YAML::Node& root, PluginManifest* manifest, std::string* error) {
    if (!root["algorithms"] || !root["algorithms"].IsSequence() || root["algorithms"].size() == 0) {
        *error = "missing or invalid field: algorithms";
        return false;
    }
    manifest->algorithms.clear();
    try {
        for (const auto& node : root["algorithms"]) {
            manifest->algorithms.push_back(node.as<std::string>());
        }
    } catch (const YAML::Exception& ex) {
        *error = std::string("algorithms entry conversion failed: ") + ex.what();
        return false;
    }
    return true;
}

/// 解析可选字段：default_timeout_ms, enabled, resources, num_threads, max_result_size_mb
bool ParseOptionalFields(const YAML::Node& root, PluginManifest* manifest, std::string* error) {
    if (root["default_timeout_ms"]) {
        try {
            manifest->defaultTimeoutMs = root["default_timeout_ms"].as<int>();
        } catch (const YAML::Exception& ex) {
            *error = std::string("default_timeout_ms conversion failed: ") + ex.what();
            return false;
        }
    }
    if (root["enabled"]) {
        try {
            manifest->enabled = root["enabled"].as<bool>();
        } catch (const YAML::Exception& ex) {
            *error = std::string("enabled conversion failed: ") + ex.what();
            return false;
        }
    }
    if (root["resources"]) {
        auto res = root["resources"];
        if (res["max_memory_mb"] && res["max_memory_mb"].IsScalar()) {
            manifest->maxMemoryMb = res["max_memory_mb"].as<int>();
        }
        if (res["cpu_shares"] && res["cpu_shares"].IsScalar()) {
            manifest->cpuShares = res["cpu_shares"].as<int>();
        }
    }
    if (root["num_threads"]) {
        try {
            manifest->numThreads = root["num_threads"].as<int>();
        } catch (const YAML::Exception& ex) {
            *error = std::string("num_threads conversion failed: ") + ex.what();
            return false;
        }
    }
    if (root["max_result_size_mb"]) {
        try {
            manifest->maxResultSizeMb = root["max_result_size_mb"].as<int>();
        } catch (const YAML::Exception& ex) {
            *error = std::string("max_result_size_mb conversion failed: ") + ex.what();
            return false;
        }
    }
    if (root["calc_function_name"] && root["calc_function_name"].IsScalar()) {
        manifest->calcFunctionName = root["calc_function_name"].as<std::string>();
    }
    if (root["calc_func_signature"] && root["calc_func_signature"].IsScalar()) {
        std::string sigStr = root["calc_func_signature"].as<std::string>();
        INFOLOG("[ParseOptionalFields] calc_func_signature: raw='%s' (pluginId=%s) "
                "before parse active=%d",
                sigStr.c_str(), manifest->pluginId.c_str(),
                static_cast<int>(manifest->calcFuncSignature));
        if (!ParseCalcFuncSignature(sigStr, manifest, error)) {
            ERRLOG("[ParseOptionalFields] calc_func_signature parse FAILED: raw='%s' err=%s "
                   "(pluginId=%s)", sigStr.c_str(), error->c_str(), manifest->pluginId.c_str());
            return false;
        }
        INFOLOG("[ParseOptionalFields] calc_func_signature parsed OK: raw='%s' -> active=%d (%s) "
                "(pluginId=%s)",
                sigStr.c_str(), static_cast<int>(manifest->calcFuncSignature),
                (manifest->calcFuncSignature == CalcFuncSignature::kCstr) ? "cstr" : "string_ref",
                manifest->pluginId.c_str());
    } else {
        WARNLOG("[ParseOptionalFields] calc_func_signature absent or non-scalar in plugin.yaml, "
                "keeping default string_ref (pluginId=%s hasField=%d)",
                manifest->pluginId.c_str(),
                static_cast<int>(root["calc_func_signature"] ? true : false));
    }
    if (root["env_script"] && root["env_script"].IsScalar()) {
        manifest->envScript = root["env_script"].as<std::string>();
    }
    return true;
}

bool ParseManifest(const fs::path& manifestPath,
                   PluginManifest* manifest,
                   std::string* error) {
    YAML::Node root;
    try {
        root = YAML::LoadFile(manifestPath.string());
    } catch (const std::exception& ex) {
        *error = ex.what();
        return false;
    }

    if (!ParseRequiredFields(root, manifest, error)) return false;
    if (!ParseEntryAndLibrary(root, manifest, error)) return false;
    if (!ParseProtocolVersion(root, manifest, error)) return false;
    if (!ParseAlgorithms(root, manifest, error)) return false;
    if (!ParseOptionalFields(root, manifest, error)) return false;

    return true;
}

}  // namespace

std::vector<std::string> NormalizeAlgorithms(const std::vector<std::string>& algorithms) {
    std::vector<std::string> normalized;
    normalized.reserve(algorithms.size());
    for (const auto& algorithm : algorithms) {
        if (!algorithm.empty()) {
            normalized.push_back(algorithm);
        }
    }
    std::sort(normalized.begin(), normalized.end());
    normalized.erase(std::unique(normalized.begin(), normalized.end()), normalized.end());
    return normalized;
}

bool LoadPluginManifest(const std::string& pluginBaseDir, PluginManifest* manifest, std::string* error) {
    if (manifest == nullptr || error == nullptr) return false;

    const fs::path dir(pluginBaseDir);
    const fs::path manifestPath = dir / "plugin.yaml";
    if (!fs::exists(manifestPath)) {
        *error = "plugin.yaml not found";
        return false;
    }

    PluginManifest parsed;
    if (!ParseManifest(manifestPath, &parsed, error)) {
        return false;
    }

    // 用 canonical + absolute 兜底（兼容路径可能不存在的场景，此时 canonical 会失败）
    {
        std::error_code ec;
        parsed.pluginBaseDir = fs::canonical(dir, ec).string();
        if (ec) {
            parsed.pluginBaseDir = fs::absolute(dir).string();
        }
    }

    // 校验 entry（若提供）
    if (!parsed.entry.empty()) {
        parsed.entryPath = (dir / parsed.entry).string();
        if (!fs::exists(parsed.entryPath)) {
            *error = "plugin entry not found: " + parsed.entryPath;
            return false;
        }
    }

    // 校验 library（若提供）
    if (!parsed.library.empty()) {
        parsed.libraryPath = (dir / parsed.library).string();
        INFOLOG("[LoadPluginManifest] library resolution: pluginBaseDir=%s library=%s -> libraryPath=%s",
                dir.string().c_str(), parsed.library.c_str(), parsed.libraryPath.c_str());
        if (!fs::exists(parsed.libraryPath)) {
            *error = "plugin library not found: " + parsed.libraryPath;
            return false;
        }
        parsed.hasLibrary = true;
    }

    // 解析 env_script（可选）：嵌入式 Python 等需要进程级环境变量的插件声明此字段，
    // GenericDylibPlugin 在 dlopen 算法 .so 之前 source 该脚本注入环境。
    // 文件缺失不阻断加载（向后兼容），仅告警并在 Initialize 时跳过注入。
    if (!parsed.envScript.empty()) {
        parsed.envScriptPath = (dir / parsed.envScript).string();
        if (!fs::exists(parsed.envScriptPath)) {
            WARNLOG("[LoadPluginManifest] env_script not found, env injection will be skipped: %s",
                    parsed.envScriptPath.c_str());
            parsed.envScriptPath.clear();
        } else {
            INFOLOG("[LoadPluginManifest] env_script resolution: pluginBaseDir=%s env_script=%s -> envScriptPath=%s",
                    dir.string().c_str(), parsed.envScript.c_str(), parsed.envScriptPath.c_str());
        }
    }

    // 预规范化 algorithms，加载后即为有序去重状态，Handshake 对比时无需重复排序。
    parsed.algorithms = NormalizeAlgorithms(parsed.algorithms);

    *manifest = parsed;
    return true;
}

std::vector<PluginManifest> DiscoverPluginManifests(const std::string& pluginRootDir,
                                                    std::vector<std::string>* errors) {
    std::vector<PluginManifest> manifests;
    const fs::path root(pluginRootDir);
    if (!fs::exists(root)) {
        if (errors != nullptr) {
            errors->push_back("plugin root dir not found: " + pluginRootDir);
        }
        return manifests;
    }

    // 两种布局：pluginRootDir 自身即包根（含 plugin.yaml）；或根下每个子目录一个包。
    std::vector<fs::path> candidates;
    if (fs::exists(root / "plugin.yaml")) {
        // 跳过含 model_info.json 的 ZIP 插件（由 PluginHost 独立进程加载）
        if (!fs::exists(root / "model_info.json")) {
            candidates.push_back(root);
        }
    } else {
        std::error_code ec;
        for (auto it = fs::directory_iterator(root, ec); it != fs::end(it); ++it) {
            if (ec) {
                if (errors != nullptr) {
                    errors->push_back("directory_iterator error: " + ec.message());
                }
                break;
            }
            const auto& entry = *it;
            bool isDir = fs::is_directory(entry.path(), ec);
            if (ec) {
                ec.clear();  // 重置后继续处理下一个 entry
                continue;
            }
            if (isDir && fs::exists(entry.path() / "plugin.yaml")) {
                // 跳过含 model_info.json 的 ZIP 插件目录（由 PluginHost 独立进程加载）
                if (fs::exists(entry.path() / "model_info.json")) {
                    continue;
                }
                candidates.push_back(entry.path());
            }
        }
    }

    for (const auto& candidate : candidates) {
        PluginManifest manifest;
        std::string error;
        if (LoadPluginManifest(candidate.string(), &manifest, &error)) {
            if (manifest.enabled) {
                manifests.push_back(manifest);
            }
        } else if (errors != nullptr) {
            errors->push_back(candidate.string() + ": " + error);
        }
    }
    return manifests;
}

// plugin.yaml 不存在时，从 model_info.json 推导全部 PluginManifest 字段。
// GenericDylibPlugin 内部也会读 model_info.json 做同样的推导，两边一致。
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

    // function 数组 → 算法名（PROPOGATION_TL → ram_linux_lib-tl）
    manifest->algorithms.clear();
    if (j.contains("function") && j["function"].is_array()) {
        for (const auto& func : j["function"]) {
            manifest->algorithms.push_back(
                DeriveAlgorithmFromFunction(func.get<std::string>(), manifest->pluginId));
        }
    }
    if (manifest->algorithms.empty())
        manifest->algorithms.push_back(manifest->pluginId);

    // 算法库文件名（GenericDylibPlugin 需要此字段）
    manifest->library = j.value("dynamic_link_lib_name", "");
    // 算法入口函数名（GenericDylibPlugin 通过 dlsym 获取）
    manifest->calcFunctionName = j.value("calc_function_name", "");
    // 环境导出脚本（可选）：嵌入式运行时插件（如内嵌 Python）声明，
    // 框架在 dlopen 算法 .so 前 source 该脚本注入进程级环境变量。
    // 缺失即空，宽松语义不报错（与 calc_func_signature 一致）。
    manifest->envScript = j.value("env_script", "");

    // 算法入口函数调用约定（默认 string_ref）。
    // 注意：model_info.json 路径保持宽松语义以向后兼容——未知值/缺失均静默当作
    // string_ref，不报错。plugin.yaml 路径（ParseOptionalFields）才做严格校验。
    {
        std::string sigStr = j.value("calc_func_signature", "string_ref");
        manifest->calcFuncSignature =
            (sigStr == "cstr") ? CalcFuncSignature::kCstr : CalcFuncSignature::kStringRef;
        // 诊断：记录 model_info.json 中 calc_func_signature 原始声明与最终生效签名，
        // 用于生产环境定位 char* 函数插件因签名未声明(默认 string_ref)导致 ABI 不匹配。
        INFOLOG("[BuildManifestFromModelJson] calc_func_signature: raw='%s' -> active=%s "
                "(pluginId=%s calcFunctionName=%s library=%s)",
                sigStr.c_str(),
                (manifest->calcFuncSignature == CalcFuncSignature::kCstr) ? "cstr" : "string_ref",
                manifest->pluginId.c_str(),
                manifest->calcFunctionName.c_str(),
                manifest->library.c_str());
    }

    // model_info.json 中不存在的字段使用默认值
    manifest->protocolVersion = kPluginProtocolVersion;
    manifest->defaultTimeoutMs = kDefaultPluginTimeoutMs;
    manifest->enabled = true;
    manifest->numThreads = 4;
    manifest->maxResultSizeMb = 0;

    manifest->algorithms = NormalizeAlgorithms(manifest->algorithms);

    return true;
}

bool BuildManifestFromModelJson(const std::string& modelInfoDir,
                                PluginManifest* manifest,
                                std::string* error)
{
    if (manifest == nullptr || error == nullptr) return false;

    // C++11: 使用 dcp::fs（来自 compat/FilesystemCompat.h），不再声明局部别名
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

    // 用 canonical + absolute 兜底（兼容路径可能不存在的场景，此时 canonical 会失败）
    {
        std::error_code ec;
        manifest->pluginBaseDir = fs::canonical(dir, ec).string();
        if (ec) {
            manifest->pluginBaseDir = fs::absolute(dir).string();
        }
    }
    return true;
}

}  // namespace dcp
