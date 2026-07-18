/**
 * @file StandaloneConfig.cpp
 * @brief Standalone 进程 YAML 配置 Adapter 实现
 */

#include "StandaloneConfig.h"

#include <stdexcept>

#include "Config/YamlReader.h"

namespace dcp {

StandaloneProcessConfig LoadStandaloneProcessConfig(const std::filesystem::path& path)
{
    const YamlReader reader(path);
    StandaloneProcessConfig config;
    config.appOptions.port = reader.GetOr<int>("standalone.port", config.appOptions.port);
    config.appOptions.maxCompletedJobs =
        reader.GetOr<int>("standalone.max_completed_jobs", config.appOptions.maxCompletedJobs);
    config.appOptions.pluginDatabasePath =
        reader.GetOr<std::string>("standalone.plugin_database_path", config.appOptions.pluginDatabasePath);
    config.appOptions.allowedPluginEndpointHosts = reader.GetOr<std::vector<std::string>>(
        "standalone.allowed_plugin_endpoint_hosts", config.appOptions.allowedPluginEndpointHosts);
    config.logging = log::LoadLogConfig(reader);

    if (config.appOptions.port <= 0 || config.appOptions.port > 65535 || config.appOptions.maxCompletedJobs < 0 ||
        config.appOptions.pluginDatabasePath.empty()) {
        throw std::runtime_error("Standalone 配置值无效");
    }
    return config;
}

}  // namespace dcp
