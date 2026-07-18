/**
 * @file WorkerConfig.cpp
 * @brief Worker 进程 YAML 配置 Adapter 实现
 */

#include "WorkerConfig.h"

#include <stdexcept>

#include "Config/YamlReader.h"

namespace dcp {

WorkerProcessConfig LoadWorkerProcessConfig(const std::filesystem::path& path)
{
    const YamlReader reader(path);
    WorkerProcessConfig config;
    config.appOptions.masterControlAddress =
        reader.GetOr<std::string>("worker.master_control_address", config.appOptions.masterControlAddress);
    config.appOptions.workerEndpoint =
        reader.GetOr<std::string>("worker.endpoint", config.appOptions.workerEndpoint);
    config.appOptions.maxConcurrency =
        reader.GetOr<int>("worker.max_concurrency", config.appOptions.maxConcurrency);
    config.appOptions.pluginDatabasePath =
        reader.GetOr<std::string>("worker.plugin_database_path", config.appOptions.pluginDatabasePath);
    config.appOptions.allowedPluginEndpointHosts = reader.GetOr<std::vector<std::string>>(
        "worker.allowed_plugin_endpoint_hosts", config.appOptions.allowedPluginEndpointHosts);
    config.logging = log::LoadLogConfig(reader);

    if (config.appOptions.masterControlAddress.empty() || config.appOptions.workerEndpoint.empty() ||
        config.appOptions.maxConcurrency <= 0 || config.appOptions.pluginDatabasePath.empty()) {
        throw std::runtime_error("Worker 配置值无效");
    }
    return config;
}

}  // namespace dcp
