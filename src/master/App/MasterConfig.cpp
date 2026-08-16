/**
 * @file MasterConfig.cpp
 * @brief Master 进程 YAML 配置适配器实现
 */

#include "App/MasterConfig.h"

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
    reader.Fill("master.channel.connect_timeout_ms", appOptions.masterConfig.channel.connectTimeoutMs);
    reader.Fill("master.channel.timeout_ms", appOptions.masterConfig.channel.timeoutMs);
    reader.Fill("master.channel.probe_timeout_ms", appOptions.masterConfig.channel.probeTimeoutMs);
    std::int64_t snapshotTtlMs = appOptions.masterConfig.workerService.snapshotTtl.count();
    std::int64_t firstSnapshotGracePeriodMs = appOptions.masterConfig.workerService.firstSnapshotGracePeriod.count();
    std::int64_t terminalRetentionMs = appOptions.masterConfig.jobRegistry.terminalRetention.count();
    reader.Fill("master.worker_directory.snapshot_ttl_ms", snapshotTtlMs);
    reader.Fill("master.worker_directory.first_snapshot_grace_period_ms", firstSnapshotGracePeriodMs);
    reader.Fill("master.job_registry.terminal_retention_ms", terminalRetentionMs);
    reader.Fill("master.job_registry.max_terminal_jobs", appOptions.masterConfig.jobRegistry.maxTerminalJobs);
    reader.Fill("master.job_registry.max_result_bytes_per_job",
                appOptions.masterConfig.jobRegistry.maxResultBytesPerJob);
    reader.Fill("master.job_registry.max_total_result_bytes", appOptions.masterConfig.jobRegistry.maxTotalResultBytes);
    reader.Fill("master.job_registry.cleanup_batch_size", appOptions.masterConfig.jobRegistry.cleanupBatchSize);
    reader.Fill("master.job_executor.worker_threads", appOptions.masterConfig.jobService.executor.workerThreads);
    reader.Fill("master.job_executor.queue_capacity", appOptions.masterConfig.jobService.executor.queueCapacity);
    std::string runtimeDbPath = appOptions.masterConfig.runtimeDb.dbPath.string();
    reader.Fill("master.runtime_db.path", runtimeDbPath);
    appOptions.masterConfig.runtimeDb.dbPath = runtimeDbPath;
    appOptions.masterConfig.runtimeDb.mode = "master";
    config.logging = log::LoadLogConfig(reader);

    if (appOptions.port <= 0 || appOptions.port > 65535 || appOptions.workerControlPort <= 0 ||
        appOptions.workerControlPort > 65535 || appOptions.masterConfig.channel.connectTimeoutMs <= 0 ||
        appOptions.masterConfig.channel.timeoutMs <= 0 || appOptions.masterConfig.channel.probeTimeoutMs <= 0 ||
        snapshotTtlMs <= 0 || firstSnapshotGracePeriodMs <= 0 || terminalRetentionMs < 0 ||
        appOptions.masterConfig.jobRegistry.maxTerminalJobs == 0 ||
        appOptions.masterConfig.jobRegistry.maxResultBytesPerJob == 0 ||
        appOptions.masterConfig.jobRegistry.maxTotalResultBytes == 0 ||
        appOptions.masterConfig.jobRegistry.maxResultBytesPerJob >
            appOptions.masterConfig.jobRegistry.maxTotalResultBytes ||
        appOptions.masterConfig.jobRegistry.cleanupBatchSize == 0 ||
        appOptions.masterConfig.jobService.executor.workerThreads == 0 ||
        appOptions.masterConfig.jobService.executor.queueCapacity == 0 ||
        appOptions.masterConfig.runtimeDb.dbPath.empty()) {
        throw std::runtime_error("Master 配置值超出允许范围");
    }
    appOptions.masterConfig.workerService.snapshotTtl = std::chrono::milliseconds(snapshotTtlMs);
    appOptions.masterConfig.workerService.firstSnapshotGracePeriod =
        std::chrono::milliseconds(firstSnapshotGracePeriodMs);
    appOptions.masterConfig.jobRegistry.terminalRetention = std::chrono::milliseconds(terminalRetentionMs);
    return config;
}

}  // namespace dcp
