/**
 * @file ConfigLoader.cpp
 * @brief 配置文件加载器实现
 *
 * 从 YAML 文件加载 Manager/Worker 配置，仅加载必要参数。
 */

#include "config/ConfigLoader.h"

#include <fstream>
#include <sstream>
#include <cstdlib>
#include <cstring>

#include <butil/files/file_path.h>
#include <butil/file_util.h>
#include <butil/logging.h>

namespace dcp {

bool ConfigLoader::FileExists(const std::string& path) {
    return butil::PathExists(butil::FilePath(path));
}

void ConfigLoader::LoadLoggingConfig(const YAML::Node& yaml, LoggingConfig& config) {
    if (!yaml["logging"]) return;

    const auto& log = yaml["logging"];
    LoadField(log, "level", config.level);
    LoadField(log, "dir", config.dir);
}

ManagerConfig ConfigLoader::LoadManagerConfig(const std::string& configPath) {
    ManagerConfig config;

    if (!configPath.empty() && FileExists(configPath)) {
        try {
            YAML::Node yaml = YAML::LoadFile(configPath);

            LoadField(yaml, "port", config.port);

            // 加载治理配置
            if (yaml["governance"]) {
                const auto& g = yaml["governance"];
                LoadField(g, "connect_timeout_ms", config.governance.connect_timeout_ms);
                LoadField(g, "task_timeout_ms", config.governance.task_timeout_ms);
                LoadField(g, "max_retry", config.governance.max_retry);
                LoadField(g, "backup_request_ms", config.governance.backup_request_ms);
                LoadField(g, "max_concurrency", config.governance.max_concurrency);
                LoadField(g, "heartbeat_timeout_sec", config.governance.heartbeat_timeout_sec);
                LoadField(g, "lease_timeout_sec", config.governance.lease_timeout_sec);
                LoadField(g, "retry_interval_sec", config.governance.retry_interval_sec);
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
                LoadField(yaml["worker"], "endpoint", config.worker.endpoint);
            }
            if (yaml["manager"]) {
                LoadField(yaml["manager"], "address", config.manager.address);
            }

            // 加载治理配置
            if (yaml["governance"]) {
                const auto& g = yaml["governance"];
                LoadField(g, "heartbeat_interval_sec", config.governance.heartbeat_interval_sec);
                LoadField(g, "connect_timeout_ms", config.governance.connect_timeout_ms);
                LoadField(g, "task_timeout_ms", config.governance.task_timeout_ms);
                LoadField(g, "max_concurrency", config.governance.max_concurrency);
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
