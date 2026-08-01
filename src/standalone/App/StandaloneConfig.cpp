/**
 * @file StandaloneConfig.cpp
 * @brief Standalone 进程 YAML 配置适配器实现
 */

#include "App/StandaloneConfig.h"

#include <stdexcept>

#include "Config/YamlReader.h"

namespace dcp {

StandaloneProcessConfig LoadStandaloneProcessConfig(const std::filesystem::path& path)
{
    const YamlReader reader(path);
    StandaloneProcessConfig config;
    auto& appOptions = config.appOptions;
    reader.Fill("standalone.port", appOptions.port);
    reader.Fill("standalone.plugin_runtime_database_path", appOptions.pluginRuntimeDatabasePath);
    reader.Fill("standalone.allowed_plugin_endpoint_hosts", appOptions.allowedPluginEndpointHosts);
    reader.Fill("standalone.plugin_lease_ttl_ms", appOptions.pluginLeaseTtlMs);
    reader.Fill("standalone.health_probe_interval_ms", appOptions.healthProbeIntervalMs);
    config.logging = log::LoadLogConfig(reader);

    if (appOptions.port <= 0 || appOptions.port > 65535 || appOptions.pluginRuntimeDatabasePath.empty() ||
        appOptions.pluginLeaseTtlMs <= 0 || appOptions.healthProbeIntervalMs <= 0) {
        throw std::runtime_error("Standalone 配置值无效");
    }
    return config;
}

}  // namespace dcp
