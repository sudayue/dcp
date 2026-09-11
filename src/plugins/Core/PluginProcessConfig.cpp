/**
 * @file PluginProcessConfig.cpp
 * @brief ModelHost 与 PluginHost 共用的进程配置实现
 */

#include "PluginProcessConfig.h"

#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>

#include "Config/YamlReader.h"
#include "Net/Endpoint.h"

namespace dcp {
namespace {

void ValidateScalarValues(const PluginProcessConfig& config)
{
    if (config.protocolVersion != kPluginProtocolVersion) {
        throw std::runtime_error("plugin.protocol_version 与当前进程协议版本不一致");
    }
    if (config.workerThreads == 0 || config.workerThreads > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        throw std::runtime_error("plugin.worker_threads 超出 brpc 可用范围");
    }
    if (config.shutdownTimeout.count() <= 0) {
        throw std::runtime_error("plugin.shutdown_timeout_ms 必须为正数");
    }
    if (config.heartbeatInterval.count() <= 0) {
        throw std::runtime_error("Plugin 心跳周期配置无效");
    }
}

void FillSize(const YamlReader& reader, std::string_view key, std::size_t* value)
{
    std::int64_t parsed = static_cast<std::int64_t>(*value);
    reader.Fill(key, parsed);
    if (parsed < 0) {
        throw std::runtime_error(std::string(key) + " 不能为负数");
    }
    *value = static_cast<std::size_t>(parsed);
}

void FillMilliseconds(const YamlReader& reader, std::string_view key, std::chrono::milliseconds* value)
{
    std::int64_t milliseconds = value->count();
    reader.Fill(key, milliseconds);
    *value = std::chrono::milliseconds(milliseconds);
}

}  // namespace

PluginProcessConfig LoadPluginProcessConfig(const std::filesystem::path& path)
{
    const YamlReader reader(path);
    PluginProcessConfig config;

    reader.Fill("plugin.package_dir", config.packageDir);
    reader.Fill("plugin.listen_endpoint", config.listenEndpoint);
    reader.Fill("plugin.advertise_endpoint", config.advertiseEndpoint);
    reader.Fill("plugin.worker_endpoint", config.workerEndpoint);
    reader.Fill("plugin.db_path", config.pluginDbPath);
    reader.Fill("plugin.protocol_version", config.protocolVersion);
    FillSize(reader, "plugin.max_running", &config.maxRunning);
    FillSize(reader, "plugin.max_queued", &config.maxQueued);
    FillSize(reader, "plugin.worker_threads", &config.workerThreads);
    FillMilliseconds(reader, "plugin.heartbeat_interval_ms", &config.heartbeatInterval);
    FillMilliseconds(reader, "plugin.shutdown_timeout_ms", &config.shutdownTimeout);
    config.logging = log::LoadLogConfig(reader);

    if (!config.listenEndpoint.empty()) {
        net::RequireFixed("plugin.listen_endpoint", config.listenEndpoint, true);
    }
    if (!config.advertiseEndpoint.empty()) {
        net::RequireFixed("plugin.advertise_endpoint", config.advertiseEndpoint);
    }
    if (!config.workerEndpoint.empty()) {
        net::RequireFixed("plugin.worker_endpoint", config.workerEndpoint);
    }
    ValidateScalarValues(config);
    return config;
}

void ValidatePluginProcessConfig(const PluginProcessConfig& config)
{
    if (!config.listenEndpoint.empty()) {
        net::RequireFixed("plugin.listen_endpoint", config.listenEndpoint, true);
    }
    if (!config.advertiseEndpoint.empty()) {
        net::RequireFixed("plugin.advertise_endpoint", config.advertiseEndpoint);
    }
    if (!config.workerEndpoint.empty()) {
        net::RequireFixed("plugin.worker_endpoint", config.workerEndpoint);
    }
    ValidateScalarValues(config);

    if (config.listenEndpoint.empty() != config.advertiseEndpoint.empty()) {
        throw std::runtime_error("服务模式必须同时配置 plugin.listen_endpoint 与 plugin.advertise_endpoint");
    }
    if (!config.workerEndpoint.empty() && config.listenEndpoint.empty()) {
        throw std::runtime_error("配置 plugin.worker_endpoint 时必须同时配置服务监听与发布 endpoint");
    }
}

std::string ResolvePluginHostConfigPath(const std::string& configPath)
{
    namespace fs = std::filesystem;
    constexpr const char* kDefaultConfigPath = "config/dcp.yaml";
    constexpr const char* kInstalledConfigPath = "/opt/dcp/conf/dcp.yaml";
    if (configPath == kDefaultConfigPath && !fs::exists(configPath) && fs::exists(kInstalledConfigPath)) {
        return kInstalledConfigPath;
    }
    return configPath;
}

}  // namespace dcp
