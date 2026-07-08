/**
 * @file ConfigLoader.cpp
 * @brief YAML 配置加载器实现
 *
 * 从 YAML 文件反序列化 AppConfig。解析模式参照 PluginManifest.cpp。
 */

#include "ConfigLoader.h"

#include <yaml-cpp/yaml.h>

#include "Log/Log.h"

namespace dcp {
namespace {

/**
 * @brief 安全读取 YAML 节点下的可选标量字段
 *
 * 节点缺失/非标量/类型不匹配时返回 defaultValue，不抛异常。
 * 统一替代历史的 SafeGetInt/SafeGetString/SafeGetBool 三份同构实现。
 */
template <typename T>
T SafeGet(const YAML::Node& parent, const char* key, const T& defaultValue) {
    if (!parent[key] || !parent[key].IsScalar()) {
        return defaultValue;
    }
    try {
        return parent[key].as<T>();
    } catch (const YAML::Exception& e) {
        DBGLOG("SafeGet: key=%s type mismatch, using default: %s", key, e.what());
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
        config->master.port = SafeGet<int>(m, "port", config->master.port);
        config->master.calculateTimeoutMs = SafeGet<int>(m, "calculate_timeout_ms",
                                                       config->master.calculateTimeoutMs);
        config->master.maxCompletedJobs = SafeGet<int>(m, "max_completed_jobs",
                                                     config->master.maxCompletedJobs);
        // job_ttl_ms 使用 int64_t，SafeGet<int> 返回 int 但值域足够（~24 天）
        config->master.jobTtlMs = SafeGet<int>(m, "job_ttl_ms",
                                              static_cast<int>(config->master.jobTtlMs));

        if (m["channel"]) {
            auto ch = m["channel"];
            config->master.channel.connectTimeoutMs = SafeGet<int>(ch, "connect_timeout_ms",
                                                                 config->master.channel.connectTimeoutMs);
            config->master.channel.timeoutMs = SafeGet<int>(ch, "timeout_ms",
                                                          config->master.channel.timeoutMs);
            config->master.channel.maxRetry = SafeGet<int>(ch, "max_retry",
                                                         config->master.channel.maxRetry);
        }
    }

    // ========== Worker 配置 ==========
    if (root["worker"]) {
        auto w = root["worker"];
        config->worker.masterAddress = SafeGet<std::string>(w, "master_address", config->worker.masterAddress);
        config->worker.endpoint = SafeGet<std::string>(w, "endpoint", config->worker.endpoint);
        config->worker.maxConcurrency = SafeGet<int>(w, "max_concurrency", config->worker.maxConcurrency);
    }

    // ========== Standalone 配置 ==========
    if (root["standalone"]) {
        auto s = root["standalone"];
        config->standalone.port = SafeGet<int>(s, "port", config->standalone.port);
        config->standalone.maxCompletedJobs = SafeGet<int>(s, "max_completed_jobs",
                                                         config->standalone.maxCompletedJobs);
    }

    // ========== 日志配置 ==========
    if (root["logging"]) {
        auto l = root["logging"];
        if (l["dir"]) {
            // 日志路径现由各进程 main 按进程类型固定（如 ./logs/master.log），不再进配置；
            // 旧 dcp.yaml 残留的 dir 项已失效，告警提示运维迁移。
            WARNLOG("logging.dir 已废弃（日志路径现由各进程按类型固定），该项被忽略");
        }
        config->logging.level = SafeGet<std::string>(l, "level", config->logging.level);
        // maxSize/maxFiles 用 int 承载（SafeGet<int>），值域远小于 int 上限；
        // 非法值回退默认：max_size<=0 会令 spdlog 构造抛异常（0）或永不轮转（负值经
        // static_cast<size_t> 转为巨值），max_files<0 无意义。
        int maxSizeInt = SafeGet<int>(l, "max_size", static_cast<int>(config->logging.maxSize));
        if (maxSizeInt <= 0) {
            WARNLOG("logging.max_size=%d 非法（须 > 0），回退默认 %zu", maxSizeInt, config->logging.maxSize);
        } else {
            config->logging.maxSize = static_cast<std::size_t>(maxSizeInt);
        }
        int maxFilesInt = SafeGet<int>(l, "max_files", static_cast<int>(config->logging.maxFiles));
        if (maxFilesInt < 0) {
            WARNLOG("logging.max_files=%d 非法（须 >= 0），回退默认 %zu", maxFilesInt, config->logging.maxFiles);
        } else {
            config->logging.maxFiles = static_cast<std::size_t>(maxFilesInt);
        }
        config->logging.console = SafeGet<bool>(l, "console", config->logging.console);
    }

    // ========== 插件配置 ==========
    if (root["plugin"]) {
        auto p = root["plugin"];
        config->plugin.catalogPath = SafeGet<std::string>(p, "catalog_path", config->plugin.catalogPath);
    }

    return true;
}

}  // namespace dcp
