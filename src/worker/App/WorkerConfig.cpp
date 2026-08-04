/**
 * @file WorkerConfig.cpp
 * @brief Worker 进程 YAML 配置适配器实现
 */

#include "App/WorkerConfig.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cctype>
#include <cstdint>
#include <string_view>
#include <stdexcept>
#include <string>
#include <system_error>

#include "Config/YamlReader.h"

namespace dcp {

namespace {

bool IsConnectableFixedEndpoint(std::string_view endpoint)
{
    const std::size_t separator = endpoint.rfind(':');
    if (separator == std::string_view::npos || separator == 0 || separator + 1 >= endpoint.size()) {
        return false;
    }
    const std::string_view host = endpoint.substr(0, separator);
    if (host == "*" || host == "0.0.0.0" || host == "::" || host == "[::]" ||
        std::any_of(host.begin(), host.end(), [](char character) {
            return std::isspace(static_cast<unsigned char>(character)) != 0;
        })) {
        return false;
    }
    int port = 0;
    const char* begin = endpoint.data() + separator + 1;
    const char* end = endpoint.data() + endpoint.size();
    const auto parsed = std::from_chars(begin, end, port);
    return parsed.ec == std::errc{} && parsed.ptr == end && port > 0 && port <= 65535;
}

}  // namespace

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
    reader.Fill("worker.max_concurrency", appOptions.maxConcurrency);
    reader.Fill("worker.allowed_plugin_endpoint_hosts", appOptions.allowedPluginEndpointHosts);
    reader.Fill("worker.plugin_lease_ttl_ms", appOptions.pluginLeaseTtlMs);
    reader.Fill("worker.health_probe_interval_ms", appOptions.healthProbeIntervalMs);
    reader.Fill("worker.health_probe.rpc_timeout_ms", appOptions.healthProbeRpcTimeoutMs);
    reader.Fill("worker.health_probe.max_concurrency", appOptions.maxConcurrentHealthProbes);
    reader.Fill("worker.control_plane.rpc_timeout_ms", appOptions.masterSession.rpcTimeoutMs);
    fillMilliseconds("worker.master_session.snapshot_interval_ms", &appOptions.masterSession.snapshotInterval);
    fillMilliseconds("worker.master_session.event_flush_deadline_ms", &appOptions.masterSession.eventFlushDeadline);
    reader.Fill("worker.master_session.event_queue_capacity", appOptions.masterSession.eventQueueCapacity);
    fillMilliseconds("worker.master_session.event_retry_interval_ms", &appOptions.masterSession.eventRetryInterval);
    reader.Fill("worker.master_session.max_event_retries", appOptions.masterSession.maxEventRetries);
    reader.Fill("worker.plugin_rpc.connect_timeout_ms", appOptions.pluginChannel.connectTimeoutMs);
    reader.Fill("worker.plugin_rpc.timeout_ms", appOptions.pluginChannel.rpcTimeoutMs);
    reader.Fill("worker.plugin_rpc.max_retry", appOptions.pluginChannel.maxRetry);
    fillMilliseconds("worker.handshake.timeout_ms", &appOptions.pluginHandshake.timeout);
    fillMilliseconds("worker.task_monitor.poll_interval_ms", &appOptions.taskService.pollInterval);
    reader.Fill("worker.task_monitor.max_concurrency", appOptions.taskService.maxConcurrentPolls);
    reader.Fill("worker.task_monitor.max_queries_per_cycle", appOptions.taskService.maxPollsPerCycle);
    reader.Fill("worker.task_monitor.query_failure_threshold", appOptions.taskService.queryFailureThreshold);
    config.logging = log::LoadLogConfig(reader);

    if (!IsConnectableFixedEndpoint(appOptions.masterControlAddress) ||
        !IsConnectableFixedEndpoint(appOptions.workerEndpoint) ||
        appOptions.maxConcurrency <= 0 ||
        appOptions.pluginLeaseTtlMs <= 0 || appOptions.healthProbeIntervalMs <= 0 ||
        appOptions.healthProbeRpcTimeoutMs <= 0 || appOptions.maxConcurrentHealthProbes == 0 ||
        appOptions.masterSession.rpcTimeoutMs <= 0 || appOptions.masterSession.snapshotInterval.count() <= 0 ||
        appOptions.masterSession.eventFlushDeadline.count() <= 0 || appOptions.masterSession.eventQueueCapacity == 0 ||
        appOptions.masterSession.eventRetryInterval.count() <= 0 || appOptions.pluginChannel.connectTimeoutMs <= 0 ||
        appOptions.pluginChannel.rpcTimeoutMs <= 0 || appOptions.pluginChannel.maxRetry < 0 ||
        appOptions.pluginHandshake.timeout.count() <= 0 || appOptions.taskService.pollInterval.count() <= 0 ||
        appOptions.taskService.maxConcurrentPolls == 0 || appOptions.taskService.maxPollsPerCycle == 0 ||
        appOptions.taskService.queryFailureThreshold == 0) {
        throw std::runtime_error("Worker 配置值无效");
    }
    return config;
}

}  // namespace dcp
