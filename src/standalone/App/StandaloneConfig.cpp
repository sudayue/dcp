/**
 * @file StandaloneConfig.cpp
 * @brief Standalone 进程 YAML 配置适配器实现
 */

#include "App/StandaloneConfig.h"

#include <stdexcept>

#include "Config/YamlReader.h"
#include "Net/Endpoint.h"

namespace dcp {
void ValidateStandaloneOptions(const StandaloneApp::Options& options)
{
    const int workerPort = static_cast<int>(net::RequireFixed(
        "standalone.worker_endpoint", options.workerEndpoint, false, true).port);
    if (options.port <= 0 || options.port > 65535 || options.workerControlPort <= 0 ||
        options.workerControlPort > 65535 || options.port == options.workerControlPort || workerPort <= 0 ||
        workerPort == options.port || workerPort == options.workerControlPort ||
        options.pluginRuntimeDatabasePath.empty() || options.workerMaxConcurrency <= 0 ||
        options.pluginLeaseTtlMs <= 0 || options.healthProbeIntervalMs <= 0) {
        throw std::runtime_error("Standalone 配置值无效");
    }
}

StandaloneProcessConfig LoadStandaloneProcessConfig(const std::filesystem::path& path)
{
    const YamlReader reader(path);
    StandaloneProcessConfig config;
    auto& options = config.appOptions;
    reader.Fill("standalone.port", options.port);
    reader.Fill("standalone.worker_control_port", options.workerControlPort);
    reader.Fill("standalone.worker_endpoint", options.workerEndpoint);
    reader.Fill("standalone.runtime_db.path", options.pluginRuntimeDatabasePath);
    reader.Fill("standalone.worker_max_concurrency", options.workerMaxConcurrency);
    reader.Fill("standalone.allowed_plugin_endpoint_hosts", options.allowedPluginEndpointHosts);
    reader.Fill("standalone.plugin_lease_ttl_ms", options.pluginLeaseTtlMs);
    reader.Fill("standalone.health_probe_interval_ms", options.healthProbeIntervalMs);
    config.logging = log::LoadLogConfig(reader);
    ValidateStandaloneOptions(options);
    return config;
}

}  // namespace dcp
