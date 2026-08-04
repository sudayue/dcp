/**
 * @file StandaloneConfig.cpp
 * @brief Standalone 进程 YAML 配置适配器实现
 */

#include "App/StandaloneConfig.h"

#include <charconv>
#include <stdexcept>
#include <string_view>
#include <system_error>

#include "Config/YamlReader.h"

namespace dcp {
namespace {

int ParseFixedLoopbackPort(std::string_view endpoint)
{
    const std::size_t separator = endpoint.rfind(':');
    if (separator == std::string_view::npos || separator == 0 || separator + 1 >= endpoint.size()) {
        return -1;
    }
    const std::string_view host = endpoint.substr(0, separator);
    if (host != "127.0.0.1" && host != "localhost") {
        return -1;
    }
    int port = 0;
    const char* begin = endpoint.data() + separator + 1;
    const char* end = endpoint.data() + endpoint.size();
    const auto parsed = std::from_chars(begin, end, port);
    if (parsed.ec != std::errc{} || parsed.ptr != end || port <= 0 || port > 65535) {
        return -1;
    }
    return port;
}

}  // namespace

void ValidateStandaloneOptions(const StandaloneApp::Options& options)
{
    const int workerPort = ParseFixedLoopbackPort(options.workerEndpoint);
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
