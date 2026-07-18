/**
 * @file MasterConfig.cpp
 * @brief Master 进程 YAML 配置 Adapter 实现
 */

#include "MasterConfig.h"

#include <stdexcept>

#include "Config/YamlReader.h"

namespace dcp {

MasterProcessConfig LoadMasterProcessConfig(const std::filesystem::path& path)
{
    const YamlReader reader(path);
    MasterProcessConfig config;
    config.appOptions.port = reader.GetOr<int>("master.port", config.appOptions.port);
    config.appOptions.workerControlPort =
        reader.GetOr<int>("master.worker_control_port", config.appOptions.workerControlPort);
    config.appOptions.masterConfig.channel.connectTimeoutMs = reader.GetOr<int>(
        "master.channel.connect_timeout_ms", config.appOptions.masterConfig.channel.connectTimeoutMs);
    config.appOptions.masterConfig.channel.timeoutMs =
        reader.GetOr<int>("master.channel.timeout_ms", config.appOptions.masterConfig.channel.timeoutMs);
    config.appOptions.masterConfig.channel.maxRetry =
        reader.GetOr<int>("master.channel.max_retry", config.appOptions.masterConfig.channel.maxRetry);
    config.appOptions.masterConfig.jobManager.calculateTimeoutMs = reader.GetOr<int>(
        "master.calculate_timeout_ms", config.appOptions.masterConfig.jobManager.calculateTimeoutMs);
    config.appOptions.masterConfig.jobManager.maxCompletedJobs = reader.GetOr<int>(
        "master.max_completed_jobs", config.appOptions.masterConfig.jobManager.maxCompletedJobs);
    config.appOptions.masterConfig.jobManager.jobTtlMs =
        reader.GetOr<std::int64_t>("master.job_ttl_ms", config.appOptions.masterConfig.jobManager.jobTtlMs);
    config.logging = log::LoadLogConfig(reader);

    if (config.appOptions.port <= 0 || config.appOptions.port > 65535 || config.appOptions.workerControlPort <= 0 ||
        config.appOptions.workerControlPort > 65535 ||
        config.appOptions.masterConfig.channel.connectTimeoutMs <= 0 ||
        config.appOptions.masterConfig.channel.timeoutMs <= 0 || config.appOptions.masterConfig.channel.maxRetry < 0 ||
        config.appOptions.masterConfig.jobManager.calculateTimeoutMs <= 0 ||
        config.appOptions.masterConfig.jobManager.maxCompletedJobs < 0 ||
        config.appOptions.masterConfig.jobManager.jobTtlMs <= 0) {
        throw std::runtime_error("Master 配置值超出允许范围");
    }
    return config;
}

}  // namespace dcp
