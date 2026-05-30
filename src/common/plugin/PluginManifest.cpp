/**
 * @file PluginManifest.cpp
 * @brief 插件包 manifest 解析实现
 *
 * ParseManifest 负责 YAML 必填项与类型；LoadPluginManifest 额外解析绝对路径并校验 entry 存在。
 */

#include "PluginManifest.h"

#include <algorithm>
#include <filesystem>

#include <yaml-cpp/yaml.h>

namespace dcp {
namespace {

bool ParseManifest(const std::filesystem::path& manifestPath,
                   PluginManifest* manifest,
                   std::string* error) {
    YAML::Node root;
    try {
        root = YAML::LoadFile(manifestPath.string());
    } catch (const std::exception& ex) {
        *error = ex.what();
        return false;
    }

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

    // entry 和 library 至少提供一个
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
    if (root["result_patterns"] && root["result_patterns"].IsSequence()) {
        for (const auto& node : root["result_patterns"]) {
            manifest->resultPatterns.push_back(node.as<std::string>());
        }
    }
    if (root["output_dir"]) {
        manifest->outputDir = root["output_dir"].as<std::string>();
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

bool LoadPluginManifest(const std::string& packageDir, PluginManifest* manifest, std::string* error) {
    if (manifest == nullptr || error == nullptr) return false;

    const std::filesystem::path dir(packageDir);
    const std::filesystem::path manifestPath = dir / "plugin.yaml";
    if (!std::filesystem::exists(manifestPath)) {
        *error = "plugin.yaml not found";
        return false;
    }

    PluginManifest parsed;
    if (!ParseManifest(manifestPath, &parsed, error)) {
        return false;
    }

    parsed.packageDir = std::filesystem::weakly_canonical(dir).string();

    // 校验 entry（若提供）
    if (!parsed.entry.empty()) {
        parsed.entryPath = (dir / parsed.entry).string();
        if (!std::filesystem::exists(parsed.entryPath)) {
            *error = "plugin entry not found: " + parsed.entryPath;
            return false;
        }
    }

    // 校验 library（若提供）
    if (!parsed.library.empty()) {
        parsed.libraryPath = (dir / parsed.library).string();
        if (!std::filesystem::exists(parsed.libraryPath)) {
            *error = "plugin library not found: " + parsed.libraryPath;
            return false;
        }
        parsed.hasLibrary = true;
    }

    // 预规范化 algorithms，加载后即为有序去重状态，Handshake 对比时无需重复排序。
    parsed.algorithms = NormalizeAlgorithms(parsed.algorithms);

    *manifest = parsed;
    return true;
}

std::vector<PluginManifest> DiscoverPluginManifests(const std::string& pluginRootDir,
                                                    std::vector<std::string>* errors) {
    std::vector<PluginManifest> manifests;
    const std::filesystem::path root(pluginRootDir);
    if (!std::filesystem::exists(root)) {
        if (errors != nullptr) {
            errors->push_back("plugin root dir not found: " + pluginRootDir);
        }
        return manifests;
    }

    // 两种布局：pluginRootDir 自身即包根（含 plugin.yaml）；或根下每个子目录一个包。
    std::vector<std::filesystem::path> candidates;
    if (std::filesystem::exists(root / "plugin.yaml")) {
        candidates.push_back(root);
    } else {
        for (const auto& entry : std::filesystem::directory_iterator(root)) {
            if (entry.is_directory() && std::filesystem::exists(entry.path() / "plugin.yaml")) {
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

}  // namespace dcp
