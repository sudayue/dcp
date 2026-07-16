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
T SafeGet(const YAML::Node& parent, const char* key, const T& defaultValue)
{
    if (!parent[key] || !parent[key].IsScalar()) {
        return defaultValue;
    }
    try {
        return parent[key].as<T>();
    } catch (const YAML::Exception& e) {
        DBGLOG("key=%s type mismatch, using default: %s", key, e.what());
        return defaultValue;
    }
}

std::vector<std::string> SafeGetStringList(const YAML::Node& parent, const char* key,
                                           const std::vector<std::string>& defaultValue)
{
    const YAML::Node value = parent[key];
    if (!value || !value.IsSequence()) {
        return defaultValue;
    }
    std::vector<std::string> result;
    try {
        for (const auto& entry : value) {
            result.push_back(entry.as<std::string>());
        }
    } catch (const YAML::Exception& error) {
        WARNLOG("配置项 %s 必须是字符串列表: %s", key, error.what());
        return defaultValue;
    }
    return result;
}

}  // namespace

bool AppConfig::LoadFromFile(const std::string& path)
{
    return LoadAppConfig(path, this);
}

bool LoadAppConfig(const std::string& path, AppConfig* config)
{
    if (!config) {
        ERRLOG("config pointer is null");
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
        auto master = root["master"];
        config->master.port = SafeGet<int>(master, "port", config->master.port);
        config->master.workerControlPort =
            SafeGet<int>(master, "worker_control_port", config->master.workerControlPort);
        config->master.calculateTimeoutMs =
            SafeGet<int>(master, "calculate_timeout_ms", config->master.calculateTimeoutMs);
        config->master.maxCompletedJobs = SafeGet<int>(master, "max_completed_jobs", config->master.maxCompletedJobs);
        // job_ttl_ms 使用 int64_t，SafeGet<int> 返回 int 但值域足够（~24 天）
        config->master.jobTtlMs = SafeGet<int>(master, "job_ttl_ms", static_cast<int>(config->master.jobTtlMs));

        if (master["channel"]) {
            auto channel = master["channel"];
            config->master.channel.connectTimeoutMs =
                SafeGet<int>(channel, "connect_timeout_ms", config->master.channel.connectTimeoutMs);
            config->master.channel.timeoutMs = SafeGet<int>(channel, "timeout_ms", config->master.channel.timeoutMs);
            config->master.channel.maxRetry = SafeGet<int>(channel, "max_retry", config->master.channel.maxRetry);
        }
    }

    // ========== Worker 配置 ==========
    if (root["worker"]) {
        auto worker = root["worker"];
        config->worker.masterControlAddress =
            SafeGet<std::string>(worker, "master_control_address", config->worker.masterControlAddress);
        config->worker.endpoint = SafeGet<std::string>(worker, "endpoint", config->worker.endpoint);
        config->worker.maxConcurrency = SafeGet<int>(worker, "max_concurrency", config->worker.maxConcurrency);
        config->worker.pluginDatabasePath =
            SafeGet<std::string>(worker, "plugin_database_path", config->worker.pluginDatabasePath);
        config->worker.allowedPluginEndpointHosts =
            SafeGetStringList(worker, "allowed_plugin_endpoint_hosts", config->worker.allowedPluginEndpointHosts);
    }

    // ========== Standalone 配置 ==========
    if (root["standalone"]) {
        auto standalone = root["standalone"];
        config->standalone.port = SafeGet<int>(standalone, "port", config->standalone.port);
        config->standalone.maxCompletedJobs =
            SafeGet<int>(standalone, "max_completed_jobs", config->standalone.maxCompletedJobs);
        config->standalone.pluginDatabasePath =
            SafeGet<std::string>(standalone, "plugin_database_path", config->standalone.pluginDatabasePath);
        config->standalone.allowedPluginEndpointHosts = SafeGetStringList(
            standalone, "allowed_plugin_endpoint_hosts", config->standalone.allowedPluginEndpointHosts);
    }

    if (root["plugin"] && root["plugin"]["security"]) {
        const auto security = root["plugin"]["security"];
        config->pluginSecurity.registrationSecret =
            SafeGet<std::string>(security, "registration_secret", config->pluginSecurity.registrationSecret);
    }

    // ========== 日志配置 ==========
    if (root["logging"]) {
        auto logging = root["logging"];
        if (logging["dir"]) {
            // 日志路径现由各进程 main 按进程类型固定（如 ./logs/master.log），不再进配置；
            // 旧 dcp.yaml 残留的 dir 项已失效，告警提示运维迁移。
            WARNLOG("logging.dir 已废弃（日志路径现由各进程按类型固定），该项被忽略");
        }
        config->logging.level = SafeGet<std::string>(logging, "level", config->logging.level);
        // maxSize/maxFiles 用 int 承载（SafeGet<int>），值域远小于 int 上限；
        // 非法值回退默认：max_size<=0 会令 spdlog 构造抛异常（0）或永不轮转（负值经
        // static_cast<size_t> 转为巨值），max_files<0 无意义。
        int maxSizeInt = SafeGet<int>(logging, "max_size", static_cast<int>(config->logging.maxSize));
        if (maxSizeInt <= 0) {
            WARNLOG("logging.max_size=%d 非法（须 > 0），回退默认 %zu", maxSizeInt, config->logging.maxSize);
        } else {
            config->logging.maxSize = static_cast<std::size_t>(maxSizeInt);
        }
        int maxFilesInt = SafeGet<int>(logging, "max_files", static_cast<int>(config->logging.maxFiles));
        if (maxFilesInt < 0) {
            WARNLOG("logging.max_files=%d 非法（须 >= 0），回退默认 %zu", maxFilesInt, config->logging.maxFiles);
        } else {
            config->logging.maxFiles = static_cast<std::size_t>(maxFilesInt);
        }
        config->logging.console = SafeGet<bool>(logging, "console", config->logging.console);
    }

    return true;
}

}  // namespace dcp
