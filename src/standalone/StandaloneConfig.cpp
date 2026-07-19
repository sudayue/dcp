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
    config.appOptions.pluginDatabasePath =
        reader.GetOr<std::string>("standalone.plugin_database_path", config.appOptions.pluginDatabasePath);
    config.appOptions.allowedPluginEndpointHosts = reader.GetOr<std::vector<std::string>>(
        "standalone.allowed_plugin_endpoint_hosts", config.appOptions.allowedPluginEndpointHosts);
    config.appOptions.pluginLeaseTtlMs =
        reader.GetOr<std::int64_t>("standalone.plugin_lease_ttl_ms", config.appOptions.pluginLeaseTtlMs);
    config.appOptions.healthProbeIntervalMs =
        reader.GetOr<std::int64_t>("standalone.health_probe_interval_ms", config.appOptions.healthProbeIntervalMs);
    config.logging = log::LoadLogConfig(reader);

    if (config.appOptions.port <= 0 || config.appOptions.port > 65535 || config.appOptions.pluginDatabasePath.empty() ||
        config.appOptions.pluginLeaseTtlMs <= 0 || config.appOptions.healthProbeIntervalMs <= 0) {
        throw std::runtime_error("Standalone 配置值无效");
    }
    return config;
}

}  // namespace dcp
