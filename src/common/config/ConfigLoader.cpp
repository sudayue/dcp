/**
 * @file ConfigLoader.cpp
 * @brief 配置文件加载器实现
 *
 * 从 YAML 文件加载 Manager/Worker 配置，支持环境变量覆盖。
 */

#include "config/ConfigLoader.h"

#include <fstream>
#include <sstream>
#include <cstdlib>
#include <cstring>
#include <sys/stat.h>

#include <butil/logging.h>

namespace dcp {

bool ConfigLoader::FileExists(const std::string& path) {
    struct stat buffer;
    return (stat(path.c_str(), &buffer) == 0);
}

void ConfigLoader::LoadLoggingConfig(const YAML::Node& yaml, LoggingConfig& config) {
    if (!yaml["logging"]) return;

    const auto& log = yaml["logging"];
    LoadField(log, "level", config.level);
    LoadField(log, "dir", config.dir);
    LoadField(log, "bufsecs", config.bufsecs);
    LoadField(log, "max_log_size", config.max_log_size);
}

ManagerConfig ConfigLoader::LoadManagerConfig(const std::string& configPath) {
    ManagerConfig config;

    if (!configPath.empty() && FileExists(configPath)) {
        try {
            YAML::Node yaml = YAML::LoadFile(configPath);

            if (yaml["manager"]) {
                LoadField(yaml["manager"], "listen", config.manager.listen);
            }
            if (yaml["store"]) {
                const auto& store = yaml["store"];
                LoadField(store, "type", config.store.type);
                LoadField(store, "db_path", config.store.db_path);
            }
            if (yaml["heartbeat"]) {
                const auto& hb = yaml["heartbeat"];
                LoadField(hb, "interval_sec", config.heartbeat.interval_sec);
                LoadField(hb, "timeout_ms", config.heartbeat.timeout_ms);
            }
            if (yaml["lease"]) {
                LoadField(yaml["lease"], "timeout_ms", config.lease.timeout_ms);
            }
            if (yaml["retry"]) {
                const auto& retry = yaml["retry"];
                LoadField(retry, "max_retry", config.retry.max_retry);
                if (retry["intervals_ms"] && retry["intervals_ms"].IsSequence()) {
                    config.retry.intervals_ms.clear();
                    for (const auto& interval : retry["intervals_ms"]) {
                        config.retry.intervals_ms.push_back(interval.as<int>());
                    }
                }
            }
            if (yaml["worker_registry"]) {
                const auto& wr = yaml["worker_registry"];
                LoadField(wr, "file", config.worker_registry.file);
                LoadField(wr, "load_balancer", config.worker_registry.load_balancer);
            }

            LoadLoggingConfig(yaml, config.logging);
            LOG(INFO) << "Loaded manager config from: " << configPath;

        } catch (const std::exception& e) {
            LOG(ERROR) << "Failed to parse YAML config: " << e.what();
            LOG(WARNING) << "Using default config";
        }
    } else {
        LOG(INFO) << "Config file not found: " << configPath << ", using defaults";
    }

    return config;
}

WorkerConfig ConfigLoader::LoadWorkerConfig(const std::string& configPath) {
    WorkerConfig config;

    if (!configPath.empty() && FileExists(configPath)) {
        try {
            YAML::Node yaml = YAML::LoadFile(configPath);

            if (yaml["worker"]) {
                const auto& worker = yaml["worker"];
                LoadField(worker, "endpoint", config.worker.endpoint);
                LoadField(worker, "version", config.worker.version);
            }
            if (yaml["manager"]) {
                LoadField(yaml["manager"], "address", config.manager.address);
            }
            if (yaml["execution"]) {
                const auto& exec = yaml["execution"];
                LoadField(exec, "max_concurrency", config.execution.max_concurrency);
                LoadField(exec, "idle_sleep_ms", config.execution.idle_sleep_ms);
                LoadField(exec, "stop_timeout_ms", config.execution.stop_timeout_ms);
            }
            if (yaml["bellhop"]) {
                const auto& bellhop = yaml["bellhop"];
                LoadField(bellhop, "output_dir", config.bellhop.output_dir);
                LoadField(bellhop, "num_threads", config.bellhop.num_threads);
            }

            LoadLoggingConfig(yaml, config.logging);
            LOG(INFO) << "Loaded worker config from: " << configPath;

        } catch (const std::exception& e) {
            LOG(ERROR) << "Failed to parse YAML config: " << e.what();
            LOG(WARNING) << "Using default config";
        }
    } else {
        LOG(INFO) << "Config file not found: " << configPath << ", using defaults";
    }

    return config;
}

}  // namespace dcp
