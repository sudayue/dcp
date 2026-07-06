/**
 * @file PluginManifestLoader.cpp
 * @brief plugin.yaml 解析实现（dcp_plugin_host 内部）
 *
 * ParseManifest 负责 YAML 必填项与类型；LoadPluginManifest 额外解析绝对路径并校验 library 存在。
 * model_info.json → manifest 的构建在 plugins/model_loader/（ZIP 机制归 model_loader）。
 */

#include "PluginManifestLoader.h"
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <yaml-cpp/yaml.h>
#include "plugin/PluginConstants.h"
#include "utils/log.h"

namespace fs = std::filesystem;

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

/// 解析 library（必填，PluginHost 通过 dlopen 加载）
bool ParseLibrary(const YAML::Node& root, PluginManifest* manifest, std::string* error) {
    bool hasLibrary = root["library"] && root["library"].IsScalar();
    if (!hasLibrary) {
        *error = "required field 'library' is missing";
        return false;
    }
    manifest->library = root["library"].as<std::string>();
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
        if (!ParseCalcFuncSignature(root["calc_func_signature"].as<std::string>(), manifest, error)) {
            return false;
        }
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
    if (!ParseLibrary(root, manifest, error)) return false;
    if (!ParseProtocolVersion(root, manifest, error)) return false;
    if (!ParseAlgorithms(root, manifest, error)) return false;
    if (!ParseOptionalFields(root, manifest, error)) return false;

    return true;
}

/// 对算法名列表做规范化：去空、排序、去重。
/// LoadPluginManifest 在解析成功后调用，manifest.algorithms 加载后即为规范化状态。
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

}  // namespace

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

    // 校验 library（必填，PluginHost 通过 dlopen 加载）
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

}  // namespace dcp
