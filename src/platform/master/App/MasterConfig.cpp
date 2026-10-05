/** @file MasterConfig.cpp @brief Master 进程 YAML 配置适配。 */
#include "MasterConfig.h"

#include <chrono>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string>

#include "Config/YamlReader.h"

namespace dcp {
MasterProcessConfig LoadMasterProcessConfig(const std::filesystem::path& path)
{
    const YamlReader reader(path);
    MasterProcessConfig config;
    auto& app = config.appOptions;
    auto& init = app.masterConfig;
    reader.Fill("master.port", app.port);
    reader.Fill("master.worker_control_port", app.workerControlPort);
    reader.Fill("master.http.worker_threads", app.http.workerThreads);
    reader.Fill("master.http.listen_address", app.http.listenAddress);
    reader.Fill("master.http.max_queued_requests", app.http.maxQueuedRequests);
    reader.Fill("master.http.payload_max_bytes", app.http.payloadMaxLength);
    reader.Fill("master.http.max_buffered_payload_bytes", app.http.maxBufferedPayloadBytes);
    reader.Fill("master.channel.connect_timeout_ms", init.channel.connectTimeoutMs);
    reader.Fill("master.channel.timeout_ms", init.channel.timeoutMs);
    reader.Fill("master.channel.probe_timeout_ms", init.channel.probeTimeoutMs);
    auto heartbeatMs = init.workerService.heartbeatTimeout.count();
    reader.Fill("master.worker_directory.heartbeat_timeout_ms", heartbeatMs);
    init.workerService.heartbeatTimeout = std::chrono::milliseconds(heartbeatMs);
    const auto resultMs = reader.Get<std::int64_t>("master.job_registry.result_retention_ms");
    auto failureMs = init.jobRegistry.failureRetention.count();
    auto tombstoneMs = init.jobRegistry.tombstoneRetention.count();
    reader.Fill("master.job_registry.failure_retention_ms", failureMs);
    reader.Fill("master.job_registry.tombstone_retention_ms", tombstoneMs);
    init.jobRegistry.resultRetention = std::chrono::milliseconds(resultMs);
    init.jobRegistry.failureRetention = std::chrono::milliseconds(failureMs);
    init.jobRegistry.tombstoneRetention = std::chrono::milliseconds(tombstoneMs);
    reader.Fill("master.job_registry.max_admitted_jobs", init.jobRegistry.maxAdmittedJobs);
    reader.Fill("master.job_registry.max_error_message_bytes", init.jobRegistry.maxErrorMessageBytes);
    reader.Fill("master.job_registry.max_diagnostic_bytes", init.jobRegistry.maxDiagnosticBytes);
    reader.Fill("master.job_registry.cleanup_batch_size", init.jobRegistry.cleanupBatchSize);
    init.resultStore.directory = reader.Get<std::string>("master.result_store.directory");
    reader.Fill("master.result_store.max_total_bytes", init.resultStore.maxTotalBytes);
    reader.Fill("master.result_store.max_result_bytes", init.resultStore.maxResultBytes);
    reader.Fill("master.result_store.min_free_bytes", init.resultStore.minFreeBytes);
    reader.Fill("master.result_store.max_downloads", init.resultStore.maxDownloads);
    for (const auto* removed :
         {"master.max_inflight_calculations", "master.job_executor.worker_threads",
          "master.job_registry.terminal_retention_ms", "master.job_registry.max_terminal_jobs",
          "master.job_registry.max_result_bytes_per_job", "master.job_registry.max_total_result_bytes"}) {
        if (reader.Contains(removed)) {
            throw std::runtime_error("配置项已移除：" + std::string(removed));
        }
    }
    reader.Fill("master.job_executor.max_inflight", init.jobService.executor.maxInflight);
    reader.Fill("master.job_executor.queue_capacity", init.jobService.executor.queueCapacity);
    reader.Fill("master.job_executor.queue_max_payload_bytes", init.jobService.executor.queueMaxPayloadBytes);
    reader.Fill("master.max_payload_bytes", init.jobService.maxPayloadBytes);
    auto sweepMs = init.jobService.sweepInterval.count();
    reader.Fill("master.job_registry.sweep_interval_ms", sweepMs);
    init.jobService.sweepInterval = std::chrono::milliseconds(sweepMs);
    auto runtimePath = init.runtimeDb.dbPath.string();
    reader.Fill("master.runtime_db.path", runtimePath);
    init.runtimeDb.dbPath = runtimePath;
    init.runtimeDb.mode = "master";
    config.logging = log::LoadLogConfig(reader);

    const auto& http = app.http;
    const auto& executor = init.jobService.executor;
    const auto maxRetention =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::hours(24 * 365)).count();
    if (app.port <= 0 || app.port > 65535 || app.workerControlPort <= 0 || app.workerControlPort > 65535 ||
        app.port == app.workerControlPort || http.workerThreads <= 0 || http.listenAddress.empty() ||
        http.maxQueuedRequests == 0 || http.payloadMaxLength == 0 || init.channel.connectTimeoutMs <= 0 ||
        init.channel.timeoutMs <= 0 || init.channel.probeTimeoutMs <= 0 || heartbeatMs <= 0 || resultMs <= 0 ||
        resultMs > maxRetention || failureMs <= 0 || failureMs > maxRetention || tombstoneMs <= 0 ||
        tombstoneMs > maxRetention || sweepMs <= 0 || init.jobRegistry.maxAdmittedJobs == 0 ||
        init.jobRegistry.maxErrorMessageBytes == 0 || init.jobRegistry.maxDiagnosticBytes == 0 ||
        init.jobRegistry.cleanupBatchSize == 0 || init.resultStore.directory.empty() ||
        init.resultStore.maxTotalBytes == 0 || init.resultStore.maxResultBytes == 0 ||
        init.resultStore.maxResultBytes > init.resultStore.maxTotalBytes ||
        init.resultStore.maxResultBytes > static_cast<std::size_t>(std::numeric_limits<int>::max()) ||
        init.resultStore.maxDownloads == 0 || executor.maxInflight == 0 || executor.queueCapacity == 0 ||
        executor.queueMaxPayloadBytes < init.jobService.maxPayloadBytes || init.jobService.maxPayloadBytes == 0 ||
        init.jobService.maxPayloadBytes > http.payloadMaxLength || init.runtimeDb.dbPath.empty()) {
        throw std::runtime_error("Master 配置值超出允许范围");
    }
    return config;
}
}  // namespace dcp
