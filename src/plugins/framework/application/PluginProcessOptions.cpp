/** @file PluginProcessOptions.cpp
 * @brief 固定端点、容量覆盖与有界期限的启动校验。
 */

#include "PluginProcessOptions.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>

#include "infra/config/YamlReader.h"
#include "infra/net/Endpoint.h"

namespace dcp::plugin {

PluginProcessOptions ReadPluginProcessOptions(const YamlReader& reader)
{
    if (reader.Contains("worker_endpoint")) {
        throw std::invalid_argument("worker_endpoint已移除，请使用本机platform_endpoint");
    }
    if (reader.Contains("temporary_data_directory") || reader.Contains("max_temporary_data_bytes")) {
        throw std::invalid_argument("旧临时数据配置已移除，请使用 payload_directory 和 max_payload_cache_size");
    }
    // 公共加载器本身拒绝旧键，避免绕过 Main 后悄悄退回默认值；插件专用配置仍由具体程序读取。
    for (const auto& [legacyKey, currentKey] :
         {std::pair<const char*, const char*>{"max_retained_input_bytes", "max_retained_input_size"},
          {"max_call_input_bytes", "max_call_input_size"},
          {"max_payload_cache_bytes", "max_payload_cache_size"},
          {"max_queued_bytes", "max_queued_size"},
          {"max_input_bytes", "max_input_size"},
          {"max_result_bytes", "max_result_size"},
          {"heartbeat_interval_ms", "heartbeat_interval"},
          {"registration_retry_backoff_ms", "registration_retry_backoff"},
          {"registration_timeout_ms", "registration_timeout"},
          {"execution_timeout_ms", "execution_timeout"},
          {"shutdown_timeout_ms", "shutdown_timeout"}}) {
        if (reader.Contains(legacyKey)) {
            throw std::invalid_argument(std::string("旧插件配置键 ") + legacyKey + " 已移除，请使用 " + currentKey);
        }
    }
    PluginProcessOptions options;
    options.listenEndpoint = reader.Get<std::string>("listen_endpoint");
    options.advertiseEndpoint = reader.Get<std::string>("advertise_endpoint");
    reader.Fill("platform_endpoint", options.platformEndpoint);
    options.instanceName = reader.Get<std::string>("instance_name");
    if (options.instanceName.empty()) {
        throw std::invalid_argument("实例 YAML 必须指定非空 instance_name");
    }
    reader.Fill("rpc_threads", options.rpcThreads);
    reader.Fill("max_live_sessions", options.maxLiveSessions);
    reader.Fill("max_retained_input_size", options.maxRetainedInputSize);
    reader.Fill("max_call_input_size", options.maxCallInputSize);
    reader.Fill("max_call_window", options.maxCallWindow);
    std::string temporaryDirectory = options.payloadDirectory.string();
    reader.Fill("payload_directory", temporaryDirectory);
    options.payloadDirectory = std::move(temporaryDirectory);
    reader.Fill("max_payload_cache_size", options.maxPayloadCacheSize);
    if (reader.Contains("enabled_operations")) {
        options.enabledOperations = reader.Get<std::vector<std::string>>("enabled_operations");
        if (options.enabledOperations.empty()) {
            throw std::invalid_argument("enabled_operations 显式配置必须为非空操作子集");
        }
    }
    reader.Fill("solver_threads", options.allowedThreads);
    const auto readDuration = [&](const char* key, std::chrono::milliseconds& value) {
        if (reader.Contains(key)) {
            value = std::chrono::milliseconds(reader.Get<std::int64_t>(key));
        }
    };
    readDuration("heartbeat_interval", options.heartbeatInterval);
    readDuration("registration_retry_backoff", options.registrationRetryBackoff);
    readDuration("registration_timeout", options.registrationTimeout);
    readDuration("execution_timeout", options.executionTimeout);
    readDuration("shutdown_timeout", options.shutdownTimeout);
    const auto readLimit = [&](const char* key, std::optional<std::size_t>& value) {
        if (reader.Contains(key)) {
            const auto number = reader.Get<std::int64_t>(key);
            if (number < 0 || static_cast<std::uint64_t>(number) > std::numeric_limits<std::size_t>::max()) {
                throw std::invalid_argument("实例容量必须为本平台支持的非负整数");
            }
            value = static_cast<std::size_t>(number);
        }
    };
    readLimit("max_running", options.maxRunning);
    readLimit("max_queued", options.maxQueued);
    readLimit("max_queued_size", options.maxQueuedSize);
    readLimit("max_input_size", options.maxInputSize);
    readLimit("max_result_size", options.maxResultSize);
    ValidatePluginProcessOptions(options);
    return options;
}

void ValidatePluginProcessOptions(const PluginProcessOptions& options)
{
    net::RequireFixed("plugin.listen_endpoint", options.listenEndpoint, true);
    net::RequireFixed("plugin.advertise_endpoint", options.advertiseEndpoint);
    if (!options.platformEndpoint.empty()) {
        net::RequireFixed("plugin.platform_endpoint", options.platformEndpoint);
    }
    if (options.instanceName.size() > 128 ||
        !std::all_of(options.instanceName.begin(), options.instanceName.end(), [](unsigned char value) {
            return value >= 32 && value != 127;
        })) {
        throw std::invalid_argument("插件实例展示名超出长度或包含控制字符");
    }
    constexpr auto kMaxInteger = std::numeric_limits<int>::max();
    if (options.rpcThreads == 0 || options.rpcThreads > static_cast<std::size_t>(kMaxInteger) ||
        options.allowedThreads == 0 || options.maxLiveSessions == 0 || options.maxLiveSessions > 65536 ||
        options.maxRetainedInputSize == 0 || options.maxCallInputSize == 0 ||
        options.maxCallInputSize > options.maxRetainedInputSize || options.maxCallWindow == 0 ||
        options.maxCallWindow > 1024 || options.payloadDirectory.empty() || options.maxPayloadCacheSize == 0 ||
        options.maxPayloadCacheSize > static_cast<std::size_t>(kMaxInteger)) {
        throw std::invalid_argument("插件 RPC 线程数或算法线程预算无效");
    }
    for (const auto duration : {options.heartbeatInterval, options.registrationTimeout, options.shutdownTimeout}) {
        if (duration.count() <= 0 || duration.count() > kMaxInteger) {
            throw std::invalid_argument("插件心跳、注册或停止期限超出范围");
        }
    }
    if (options.executionTimeout.count() < 0 || options.executionTimeout.count() > kMaxInteger ||
        options.registrationRetryBackoff.count() <= 0 || options.registrationRetryBackoff.count() > 30000) {
        throw std::invalid_argument("插件执行看门狗或注册退避期限超出范围");
    }
    for (const auto limit : {options.maxRunning, options.maxInputSize, options.maxResultSize}) {
        if (limit && (*limit == 0 || *limit > static_cast<std::size_t>(kMaxInteger))) {
            throw std::invalid_argument("插件执行槽、输入或结果容量覆盖无效");
        }
    }
}

}  // namespace dcp::plugin
