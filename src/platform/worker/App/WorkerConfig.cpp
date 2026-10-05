/**
 * @file WorkerConfig.cpp
 * @brief Worker 进程 YAML 配置适配器实现
 */

#include "App/WorkerConfig.h"

#include <chrono>
#include <cstdint>
#include <stdexcept>
#include <string>

#include "Config/YamlReader.h"
#include "Net/Endpoint.h"

namespace dcp {

WorkerProcessConfig LoadWorkerProcessConfig(const std::filesystem::path& path)
{
    const YamlReader reader(path);
    WorkerProcessConfig config;
    auto& appOptions = config.appOptions;
    const auto fillMilliseconds = [&reader](const std::string& key, std::chrono::milliseconds* duration) {
        std::int64_t value = duration->count();
        reader.Fill(key, value);
        *duration = std::chrono::milliseconds(value);
    };
    reader.Fill("worker.master_control_address", appOptions.masterControlAddress);
    reader.Fill("worker.endpoint", appOptions.workerEndpoint);
    reader.Fill("worker.max_input_bytes", appOptions.maxInputBytes);
    reader.Fill("worker.max_concurrency", appOptions.maxConcurrency);
    reader.Fill("worker.allowed_plugin_endpoint_hosts", appOptions.allowedPluginEndpointHosts);
    reader.Fill("worker.plugin_heartbeat_timeout_ms", appOptions.pluginHeartbeatTimeoutMs);
    reader.Fill("worker.control_plane.rpc_timeout_ms", appOptions.masterSession.rpcTimeoutMs);
    fillMilliseconds("worker.master_session.heartbeat_interval_ms", &appOptions.masterSession.heartbeatInterval);
    reader.Fill("worker.plugin_rpc.connect_timeout_ms", appOptions.pluginChannel.connectTimeoutMs);
    reader.Fill("worker.plugin_rpc.timeout_ms", appOptions.pluginChannel.rpcTimeoutMs);
    fillMilliseconds("worker.plugin_rpc.probe_timeout_ms", &appOptions.pluginChannel.probeTimeout);
    config.logging = log::LoadLogConfig(reader);

    try {
        net::RequireFixed("worker.master_control_address", appOptions.masterControlAddress);
        net::RequireFixed("worker.endpoint", appOptions.workerEndpoint);
    } catch (const std::runtime_error& error) {
        throw std::runtime_error("Worker endpoint 配置无效: " + std::string(error.what()));
    }

    if (appOptions.maxInputBytes == 0 || appOptions.maxInputBytes > 256 * 1024 * 1024 ||
        appOptions.maxConcurrency <= 0 || appOptions.pluginHeartbeatTimeoutMs <= 0 ||
        appOptions.masterSession.rpcTimeoutMs <= 0 || appOptions.masterSession.heartbeatInterval.count() <= 0 ||
        appOptions.pluginChannel.connectTimeoutMs <= 0 || appOptions.pluginChannel.rpcTimeoutMs <= 0 ||
        appOptions.pluginChannel.probeTimeout.count() <= 0) {
        throw std::runtime_error("Worker 配置值无效");
    }
    return config;
}

}  // namespace dcp
