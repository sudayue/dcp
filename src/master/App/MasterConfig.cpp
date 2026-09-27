/**
 * @file MasterConfig.cpp
 * @brief Master 进程 YAML 配置适配器实现
 */

#include "MasterConfig.h"

#include <chrono>
#include <cstdint>
#include <stdexcept>
#include <string>

#include "Config/YamlReader.h"

namespace dcp {

MasterProcessConfig LoadMasterProcessConfig(const std::filesystem::path& path)
{
    const YamlReader reader(path);
    MasterProcessConfig config;
    auto& appOptions = config.appOptions;
    reader.Fill("master.port", appOptions.port);
    reader.Fill("master.worker_control_port", appOptions.workerControlPort);
    reader.Fill("master.http.worker_threads", appOptions.http.workerThreads);
    reader.Fill("master.http.listen_address", appOptions.http.listenAddress);
    reader.Fill("master.http.max_queued_requests", appOptions.http.maxQueuedRequests);
    reader.Fill("master.http.payload_max_bytes", appOptions.http.payloadMaxLength);
    reader.Fill("master.channel.connect_timeout_ms", appOptions.masterConfig.channel.connectTimeoutMs);
    reader.Fill("master.channel.timeout_ms", appOptions.masterConfig.channel.timeoutMs);
    reader.Fill("master.channel.probe_timeout_ms", appOptions.masterConfig.channel.probeTimeoutMs);
    std::int64_t heartbeatTimeoutMs = appOptions.masterConfig.workerService.heartbeatTimeout.count();
    std::int64_t terminalRetentionMs = appOptions.masterConfig.jobRegistry.terminalRetention.count();
    reader.Fill("master.worker_directory.heartbeat_timeout_ms", heartbeatTimeoutMs);
    reader.Fill("master.job_registry.terminal_retention_ms", terminalRetentionMs);
    reader.Fill("master.job_registry.max_terminal_jobs", appOptions.masterConfig.jobRegistry.maxTerminalJobs);
    reader.Fill("master.job_registry.max_result_bytes_per_job",
                appOptions.masterConfig.jobRegistry.maxResultBytesPerJob);
    reader.Fill("master.job_registry.max_total_result_bytes", appOptions.masterConfig.jobRegistry.maxTotalResultBytes);
    reader.Fill("master.job_registry.max_error_message_bytes",
                appOptions.masterConfig.jobRegistry.maxErrorMessageBytes);
    reader.Fill("master.job_registry.cleanup_batch_size", appOptions.masterConfig.jobRegistry.cleanupBatchSize);
    if (reader.Contains("master.job_executor.worker_threads")) {
        throw std::runtime_error("master.job_executor.worker_threads 已移除，请改用 max_inflight");
    }
    reader.Fill("master.job_executor.max_inflight", appOptions.masterConfig.jobService.executor.maxInflight);
    reader.Fill("master.job_executor.queue_capacity", appOptions.masterConfig.jobService.executor.queueCapacity);
    reader.Fill("master.job_executor.queue_max_payload_bytes",
                appOptions.masterConfig.jobService.executor.queueMaxPayloadBytes);
    reader.Fill("master.max_inflight_calculations", appOptions.masterConfig.jobService.maxInflightCalculations);
    reader.Fill("master.max_payload_bytes", appOptions.masterConfig.jobService.maxPayloadBytes);
    std::string runtimeDbPath = appOptions.masterConfig.runtimeDb.dbPath.string();
    reader.Fill("master.runtime_db.path", runtimeDbPath);
    appOptions.masterConfig.runtimeDb.dbPath = runtimeDbPath;
    appOptions.masterConfig.runtimeDb.mode = "master";
    config.logging = log::LoadLogConfig(reader);

    const auto& http = appOptions.http;
    const auto& jobService = appOptions.masterConfig.jobService;
    if (appOptions.port <= 0 || appOptions.port > 65535 || appOptions.workerControlPort <= 0 ||
        appOptions.workerControlPort > 65535 || http.workerThreads <= 0 || http.listenAddress.empty() ||
        // 两项上限为 0 在 cpp-httplib 中意味着“不限制”，会使停机排空与内存无界
        http.maxQueuedRequests == 0 || http.payloadMaxLength == 0 ||
        appOptions.masterConfig.channel.connectTimeoutMs <= 0 || appOptions.masterConfig.channel.timeoutMs <= 0 ||
        appOptions.masterConfig.channel.probeTimeoutMs <= 0 || heartbeatTimeoutMs <= 0 || terminalRetentionMs < 0 ||
        appOptions.masterConfig.jobRegistry.maxTerminalJobs == 0 ||
        appOptions.masterConfig.jobRegistry.maxResultBytesPerJob == 0 ||
        appOptions.masterConfig.jobRegistry.maxTotalResultBytes == 0 ||
        appOptions.masterConfig.jobRegistry.maxResultBytesPerJob >
            appOptions.masterConfig.jobRegistry.maxTotalResultBytes ||
        appOptions.masterConfig.jobRegistry.maxErrorMessageBytes == 0 ||
        appOptions.masterConfig.jobRegistry.cleanupBatchSize == 0 || jobService.executor.maxInflight == 0 ||
        jobService.executor.queueCapacity == 0 || jobService.executor.queueMaxPayloadBytes == 0 ||
        // 排队字节预算必须能容下至少一份最大输入，否则大输入永远无法入队
        jobService.executor.queueMaxPayloadBytes < jobService.maxPayloadBytes ||
        jobService.maxInflightCalculations == 0 || jobService.maxPayloadBytes == 0 ||
        appOptions.masterConfig.runtimeDb.dbPath.empty()) {
        throw std::runtime_error("Master 配置值超出允许范围");
    }
    appOptions.masterConfig.workerService.heartbeatTimeout = std::chrono::milliseconds(heartbeatTimeoutMs);
    appOptions.masterConfig.jobRegistry.terminalRetention = std::chrono::milliseconds(terminalRetentionMs);
    return config;
}

}  // namespace dcp
