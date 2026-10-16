/** @file PluginProcessOptions.cpp
 * @brief 部署参数读取与内部启动策略校验。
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

PluginProcessOptions ReadPluginProcessOptions(
    const YamlReader& reader, const std::filesystem::path& defaultPayloadDirectory
)
{
    PluginProcessOptions options;
    options.payloadDirectory = defaultPayloadDirectory;
    options.logging = log::LoadLogConfig(reader);
    options.listenEndpoint = reader.Get<std::string>("listen_endpoint");
    options.advertiseEndpoint = reader.Get<std::string>("advertise_endpoint");
    reader.Fill("platform_endpoint", options.platformEndpoint);
    options.instanceName = reader.Get<std::string>("instance_name");
    if (options.instanceName.empty()) {
        throw std::invalid_argument("实例 YAML 必须指定非空 instance_name");
    }
    std::string temporaryDirectory = options.payloadDirectory.string();
    reader.Fill("payload_directory", temporaryDirectory);
    options.payloadDirectory = std::move(temporaryDirectory);
    if (reader.Contains("enabled_operations")) {
        options.enabledOperations = reader.Get<std::vector<std::string>>("enabled_operations");
        if (options.enabledOperations.empty()) {
            throw std::invalid_argument("enabled_operations 显式配置必须为非空操作子集");
        }
    }
    if (reader.Contains("max_running")) {
        const auto number = reader.Get<std::int64_t>("max_running");
        if (number < 0 || static_cast<std::uint64_t>(number) > std::numeric_limits<std::size_t>::max()) {
            throw std::invalid_argument("max_running 必须为本平台支持的正整数");
        }
        options.maxRunning = static_cast<std::size_t>(number);
    }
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
