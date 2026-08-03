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
    // 新配置与 Master 统一使用 runtime_db.path；旧键保留到 C07 部署配置迁移完成。
    reader.Fill("standalone.plugin_runtime_database_path", appOptions.pluginRuntimeDatabasePath);
    reader.Fill("standalone.runtime_db.path", appOptions.pluginRuntimeDatabasePath);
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
