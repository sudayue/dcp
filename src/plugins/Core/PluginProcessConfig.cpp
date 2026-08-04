/**
 * @file PluginProcessConfig.cpp
 * @brief ModelHost 与 PluginHost 共用的进程配置实现
 */

#include "plugins/Core/PluginProcessConfig.h"

#include <algorithm>
#include <charconv>
#include <cctype>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>

#include "Config/YamlReader.h"

namespace dcp {
namespace {

struct ParsedEndpoint
{
    std::string_view host;
    int port = 0;
};

ParsedEndpoint ParseEndpoint(std::string_view name, std::string_view endpoint)
{
    const std::size_t separator = endpoint.rfind(':');
    if (separator == std::string_view::npos || separator == 0 || separator + 1 >= endpoint.size()) {
        throw std::runtime_error(std::string(name) + " 必须使用固定的 host:port");
    }

    const std::string_view host = endpoint.substr(0, separator);
    if (std::any_of(host.begin(), host.end(), [](char character) {
            return std::isspace(static_cast<unsigned char>(character)) != 0;
        })) {
        throw std::runtime_error(std::string(name) + " 的 host 无效");
    }

    int port = 0;
    const char* begin = endpoint.data() + separator + 1;
    const char* end = endpoint.data() + endpoint.size();
    const auto parsed = std::from_chars(begin, end, port);
    if (parsed.ec != std::errc{} || parsed.ptr != end || port <= 0 || port > 65535) {
        throw std::runtime_error(std::string(name) + " 必须使用固定的 1..65535 端口");
    }
    return ParsedEndpoint{host, port};
}

bool IsWildcardHost(std::string_view host)
{
    return host == "*" || host == "0.0.0.0" || host == "::" || host == "[::]";
}

void ValidateEndpoint(std::string_view name, std::string_view endpoint, bool allowWildcard)
{
    if (endpoint.empty()) {
        return;
    }
    const ParsedEndpoint parsed = ParseEndpoint(name, endpoint);
    if (!allowWildcard && IsWildcardHost(parsed.host)) {
        throw std::runtime_error(std::string(name) + " 必须使用可反连的固定主机地址");
    }
}

void ValidateScalarValues(const PluginProcessConfig& config)
{
    if (config.protocolVersion != kPluginProtocolVersion) {
        throw std::runtime_error("plugin.protocol_version 与当前进程协议版本不一致");
    }
    if (config.workerThreads == 0 ||
        config.workerThreads > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        throw std::runtime_error("plugin.worker_threads 超出 brpc 可用范围");
    }
    if (config.leaseTtl.count() <= 0 || config.renewInterval.count() <= 0 ||
        config.renewInterval >= config.leaseTtl) {
        throw std::runtime_error("Plugin 租约与续租周期配置无效");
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
    FillMilliseconds(reader, "plugin.lease_ttl_ms", &config.leaseTtl);
    FillMilliseconds(reader, "plugin.renew_interval_ms", &config.renewInterval);
    config.logging = log::LoadLogConfig(reader);

    ValidateEndpoint("plugin.listen_endpoint", config.listenEndpoint, true);
    ValidateEndpoint("plugin.advertise_endpoint", config.advertiseEndpoint, false);
    ValidateEndpoint("plugin.worker_endpoint", config.workerEndpoint, false);
    ValidateScalarValues(config);
    return config;
}

void ValidatePluginProcessConfig(const PluginProcessConfig& config)
{
    ValidateEndpoint("plugin.listen_endpoint", config.listenEndpoint, true);
    ValidateEndpoint("plugin.advertise_endpoint", config.advertiseEndpoint, false);
    ValidateEndpoint("plugin.worker_endpoint", config.workerEndpoint, false);
    ValidateScalarValues(config);

    if (config.listenEndpoint.empty() != config.advertiseEndpoint.empty()) {
        throw std::runtime_error("服务模式必须同时配置 plugin.listen_endpoint 与 plugin.advertise_endpoint");
    }
    if (!config.workerEndpoint.empty() && config.listenEndpoint.empty()) {
        throw std::runtime_error("配置 plugin.worker_endpoint 时必须同时配置服务监听与发布 endpoint");
    }
}

}  // namespace dcp
