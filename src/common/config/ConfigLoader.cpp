/**
 * @file ConfigLoader.cpp
 * @brief YAML 配置加载器实现
 *
 * 从 YAML 文件反序列化 AppConfig。解析模式参照 PluginManifest.cpp。
 */

#include "ConfigLoader.h"

#include <yaml-cpp/yaml.h>

namespace dcp {
namespace {

/**
 * @brief 安全读取 YAML 节点下的可选 int 字段
 */
int SafeGetInt(const YAML::Node& parent, const char* key, int defaultValue) {
    if (!parent[key] || !parent[key].IsScalar()) {
        return defaultValue;
    }
    try {
        return parent[key].as<int>();
    } catch (const YAML::Exception&) {
        return defaultValue;
    }
}

/**
 * @brief 安全读取 YAML 节点下的可选 string 字段
 */
std::string SafeGetString(const YAML::Node& parent, const char* key,
                          const std::string& defaultValue) {
    if (!parent[key] || !parent[key].IsScalar()) {
        return defaultValue;
    }
    try {
        return parent[key].as<std::string>();
    } catch (const YAML::Exception&) {
        return defaultValue;
    }
}

}  // namespace

bool AppConfig::LoadFromFile(const std::string& path) {
    return LoadAppConfig(path, this, nullptr);
}

bool LoadAppConfig(const std::string& path, AppConfig* config, std::string* error) {
    if (!config) return false;

    YAML::Node root;
    try {
        root = YAML::LoadFile(path);
    } catch (const std::exception& ex) {
        if (error) *error = ex.what();
        return false;
    }

    // 空文件或仅含注释的 YAML 产生 Null 节点，视为有效（全用默认值）
    if (root.IsNull()) {
        return true;
    }

    if (!root.IsMap()) {
        if (error) *error = "config root must be a map";
        return false;
    }

    // ========== Master 配置 ==========
    if (root["master"]) {
        auto m = root["master"];
        config->master.port = SafeGetInt(m, "port", config->master.port);
        config->master.outputDir = SafeGetString(m, "output_dir", config->master.outputDir);
        config->master.retentionHours = SafeGetInt(m, "retention_hours", config->master.retentionHours);
        config->master.workersList = SafeGetString(m, "workers_list", config->master.workersList);
        config->master.calculateTimeoutMs = SafeGetInt(m, "calculate_timeout_ms",
                                                       config->master.calculateTimeoutMs);
        config->master.maxCompletedJobs = SafeGetInt(m, "max_completed_jobs",
                                                     config->master.maxCompletedJobs);

        if (m["channel"]) {
            auto ch = m["channel"];
            config->master.channel.connectTimeoutMs = SafeGetInt(ch, "connect_timeout_ms",
                                                                 config->master.channel.connectTimeoutMs);
            config->master.channel.timeoutMs = SafeGetInt(ch, "timeout_ms",
                                                          config->master.channel.timeoutMs);
            config->master.channel.maxRetry = SafeGetInt(ch, "max_retry",
                                                         config->master.channel.maxRetry);
        }
    }

    // ========== Worker 配置 ==========
    if (root["worker"]) {
        auto w = root["worker"];
        config->worker.masterAddress = SafeGetString(w, "master_address", config->worker.masterAddress);
        config->worker.endpoint = SafeGetString(w, "endpoint", config->worker.endpoint);
        config->worker.outputDir = SafeGetString(w, "output_dir", config->worker.outputDir);
        config->worker.pluginDir = SafeGetString(w, "plugin_dir", config->worker.pluginDir);
        config->worker.maxConcurrency = SafeGetInt(w, "max_concurrency", config->worker.maxConcurrency);
    }

    // ========== Standalone 配置 ==========
    if (root["standalone"]) {
        auto s = root["standalone"];
        config->standalone.port = SafeGetInt(s, "port", config->standalone.port);
        config->standalone.outputDir = SafeGetString(s, "output_dir", config->standalone.outputDir);
    }

    // ========== 日志配置 ==========
    if (root["logging"]) {
        auto l = root["logging"];
        config->logging.level = SafeGetString(l, "level", config->logging.level);
        config->logging.dir = SafeGetString(l, "dir", config->logging.dir);
    }

    return true;
}

}  // namespace dcp
