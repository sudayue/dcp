/**
 * @file ConfigLoader.cpp
 * @brief YAML 配置加载器实现
 *
 * 从 YAML 文件反序列化 AppConfig。解析模式参照 PluginManifest.cpp。
 */

#include "ConfigLoader.h"

#include <yaml-cpp/yaml.h>

#include "log/Log.h"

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
    } catch (const YAML::Exception& e) {
        DBGLOG("SafeGetInt: key=%s type mismatch, using default=%d: %s", key, defaultValue, e.what());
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
    } catch (const YAML::Exception& e) {
        DBGLOG("SafeGetString: key=%s type mismatch, using default='%s': %s",
               key, defaultValue.c_str(), e.what());
        return defaultValue;
    }
}

/**
 * @brief 安全读取 YAML 节点下的可选 bool 字段
 */
bool SafeGetBool(const YAML::Node& parent, const char* key, bool defaultValue) {
    if (!parent[key] || !parent[key].IsScalar()) {
        return defaultValue;
    }
    try {
        return parent[key].as<bool>();
    } catch (const YAML::Exception& e) {
        DBGLOG("SafeGetBool: key=%s type mismatch, using default=%d: %s", key, defaultValue, e.what());
        return defaultValue;
    }
}

}  // namespace

bool AppConfig::LoadFromFile(const std::string& path) {
    return LoadAppConfig(path, this);
}

bool LoadAppConfig(const std::string& path, AppConfig* config) {
    if (!config) {
        ERRLOG("LoadAppConfig: config pointer is null");
        return false;
    }

    YAML::Node root;
    try {
        root = YAML::LoadFile(path);
    } catch (const std::exception& e) {
        ERRLOG("Failed to load config file: %s, error: %s", path.c_str(), e.what());
        return false;
    }

    // 空文件或仅含注释的 YAML 产生 Null 节点，视为有效（全用默认值）
    if (root.IsNull()) {
        return true;
    }

    if (!root.IsMap()) {
        ERRLOG("Config file root must be a map: %s", path.c_str());
        return false;
    }

    // ========== Master 配置 ==========
    if (root["master"]) {
        auto m = root["master"];
        config->master.port = SafeGetInt(m, "port", config->master.port);
        config->master.calculateTimeoutMs = SafeGetInt(m, "calculate_timeout_ms",
                                                       config->master.calculateTimeoutMs);
        config->master.maxCompletedJobs = SafeGetInt(m, "max_completed_jobs",
                                                     config->master.maxCompletedJobs);
        // job_ttl_ms 使用 int64_t，SafeGetInt 返回 int 但值域足够（~24 天）
        config->master.jobTtlMs = SafeGetInt(m, "job_ttl_ms",
                                              static_cast<int>(config->master.jobTtlMs));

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
        config->worker.maxConcurrency = SafeGetInt(w, "max_concurrency", config->worker.maxConcurrency);
    }

    // ========== Standalone 配置 ==========
    if (root["standalone"]) {
        auto s = root["standalone"];
        config->standalone.port = SafeGetInt(s, "port", config->standalone.port);
        config->standalone.maxCompletedJobs = SafeGetInt(s, "max_completed_jobs",
                                                         config->standalone.maxCompletedJobs);
    }

    // ========== 日志配置 ==========
    if (root["logging"]) {
        auto l = root["logging"];
        config->logging.level = SafeGetString(l, "level", config->logging.level);
        // maxSize/maxFiles 用 int 承载（SafeGetInt），值域远小于 int 上限
        config->logging.maxSize = static_cast<std::size_t>(
            SafeGetInt(l, "max_size", static_cast<int>(config->logging.maxSize)));
        config->logging.maxFiles = static_cast<std::size_t>(
            SafeGetInt(l, "max_files", static_cast<int>(config->logging.maxFiles)));
        config->logging.console = SafeGetBool(l, "console", config->logging.console);
    }

    // ========== 插件配置 ==========
    if (root["plugin"]) {
        auto p = root["plugin"];
        config->plugin.catalogPath = SafeGetString(p, "catalog_path", config->plugin.catalogPath);
    }

    return true;
}

}  // namespace dcp
