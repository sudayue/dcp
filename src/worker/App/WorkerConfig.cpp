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

    try {
        net::RequireFixed("worker.master_control_address", appOptions.masterControlAddress);
        net::RequireFixed("worker.endpoint", appOptions.workerEndpoint);
    } catch (const std::runtime_error& error) {
        throw std::runtime_error("Worker endpoint 配置无效: " + std::string(error.what()));
    }

    if (appOptions.maxConcurrency <= 0 ||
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
