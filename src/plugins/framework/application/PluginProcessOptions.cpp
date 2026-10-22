/** @file PluginProcessOptions.cpp
 * @brief 部署参数读取与内部启动策略校验。
 */

#include "PluginProcessOptions.h"

#include <algorithm>
#include <chrono>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>

#include "infra/config/YamlReader.h"
#include "infra/net/Endpoint.h"

namespace dcp::plugin {

PluginProcessOptions ReadPluginProcessOptions(
    const YamlReader& reader, const std::filesystem::path& defaultPayloadDirectory, const std::string& defaultLogFile
)
{
    PluginProcessOptions options;
    options.memoryMaxBytes = reader.Get<std::size_t>("memory_max_bytes");
    options.managedMemoryBytes = reader.Get<std::size_t>("managed_memory_bytes");
    options.payloadDirectory = defaultPayloadDirectory;
    options.logging = log::LoadLogConfig(reader);
    options.logFile = reader.GetOr<std::string>("log_file", defaultLogFile);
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
    return options;
}

void ValidatePluginProcessOptions(const PluginProcessOptions& options)
{
    if (options.managedMemoryBytes == 0 || options.memoryMaxBytes <= options.managedMemoryBytes) {
        throw std::invalid_argument("插件必须显式配置 0 < managed_memory_bytes < memory_max_bytes");
    }
    constexpr bool kAllowWildcardListenAddress = true;
    net::RequireFixed("plugin.listen_endpoint", options.listenEndpoint, kAllowWildcardListenAddress);
    net::RequireFixed("plugin.advertise_endpoint", options.advertiseEndpoint);
    if (!options.platformEndpoint.empty()) {
        net::RequireFixed("plugin.platform_endpoint", options.platformEndpoint);
    }
    if (options.instanceName.size() > kMaxPluginInstanceNameBytes ||
        !std::all_of(options.instanceName.begin(), options.instanceName.end(), [](unsigned char value) {
            return value >= 32 && value != 127;
        })) {
        throw std::invalid_argument("插件实例展示名超出长度或包含控制字符");
    }
    constexpr auto kMaxInteger = std::numeric_limits<int>::max();
    if (options.rpcThreads == 0 || options.rpcThreads > static_cast<std::size_t>(kMaxInteger)) {
        throw std::invalid_argument("插件 rpcThreads 必须在 1 至 int 最大值范围内");
    }
    if (options.allowedThreads == 0) {
        throw std::invalid_argument("插件 allowedThreads 必须为正数");
    }
    if (options.maxLiveSessions == 0 || options.maxLiveSessions > 65536) {
        throw std::invalid_argument("插件 maxLiveSessions 必须在 1 至 65536 范围内");
    }
    if (options.maxRetainedInputSize == 0 || options.maxCallInputSize == 0 ||
        options.maxCallInputSize > options.maxRetainedInputSize) {
        throw std::invalid_argument("插件 maxCallInputSize 与 maxRetainedInputSize 必须为正，且单次输入不得超过总额");
    }
    if (options.maxCallWindow == 0 || options.maxCallWindow > 1024) {
        throw std::invalid_argument("插件 maxCallWindow 必须在 1 至 1024 范围内");
    }
    if (options.payloadDirectory.empty()) {
        throw std::invalid_argument("插件 payloadDirectory 不得为空");
    }
    if (options.maxPayloadCacheSize == 0 || options.maxPayloadCacheSize > static_cast<std::size_t>(kMaxInteger)) {
        throw std::invalid_argument("插件 maxPayloadCacheSize 必须在 1 至 int 最大值范围内");
    }
    for (const auto& [field, duration] :
         {std::pair{"heartbeatInterval", options.heartbeatInterval},
          std::pair{"registrationTimeout", options.registrationTimeout},
          std::pair{"shutdownTimeout", options.shutdownTimeout}}) {
        if (duration.count() <= 0 || duration.count() > kMaxInteger) {
            throw std::invalid_argument(std::string("插件 ") + field + " 必须在 1 至 int 最大值毫秒范围内");
        }
    }
    if (options.executionTimeout.count() < 0 || options.executionTimeout.count() > kMaxInteger) {
        throw std::invalid_argument("插件 executionTimeout 必须在 0 至 int 最大值毫秒范围内");
    }
    if (options.registrationRetryBackoff.count() <= 0 || options.registrationRetryBackoff.count() > 30000) {
        throw std::invalid_argument("插件 registrationRetryBackoff 必须在 1 至 30000 毫秒范围内");
    }
    for (const auto& [field, limit] :
         {std::pair{"maxRunning", options.maxRunning}, std::pair{"maxInputSize", options.maxInputSize},
          std::pair{"maxResultSize", options.maxResultSize}}) {
        if (limit && (*limit == 0 || *limit > static_cast<std::size_t>(kMaxInteger))) {
            throw std::invalid_argument(std::string("插件 ") + field + " 容量覆盖必须在 1 至 int 最大值范围内");
        }
    }
}

}  // namespace dcp::plugin
