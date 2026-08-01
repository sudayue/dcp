/**
 * @file PluginProcessConfig.cpp
 * @brief 插件进程（Model/Host）共用 YAML 配置适配器实现
 */

#include "plugins/Core/PluginProcessConfig.h"

#include <charconv>
#include <stdexcept>

#include "Config/YamlReader.h"

namespace dcp {
namespace {

/**
 * @brief 校验 RPC endpoint 的主机和端口格式
 * @param endpoint 待校验 endpoint
 * @return 格式有效时返回 true
 */
bool IsValidEndpoint(const std::string& endpoint)
{
    const std::size_t separator = endpoint.rfind(':');
    if (separator == std::string::npos || separator == 0 || separator + 1 >= endpoint.size()) {
        return false;
    }

    int port = 0;
    const std::string portText = endpoint.substr(separator + 1);
    const auto parseResult = std::from_chars(portText.data(), portText.data() + portText.size(), port);
    return parseResult.ec == std::errc{} && parseResult.ptr == portText.data() + portText.size() && port > 0 &&
           port <= 65535;
}

}  // namespace

PluginProcessConfig LoadPluginProcessConfig(const std::filesystem::path& path)
{
    const YamlReader reader(path);
    PluginProcessConfig config;
    config.logging = log::LoadLogConfig(reader);

    if (reader.Has("plugin.worker_endpoint")) {
        config.workerEndpoint = reader.Get<std::string>("plugin.worker_endpoint");
    }

    if (reader.Has("plugin.db_path")) {
        config.pluginDbPath = reader.Get<std::string>("plugin.db_path");
    }

    if (config.workerEndpoint.has_value() && !IsValidEndpoint(*config.workerEndpoint)) {
        throw std::runtime_error("插件进程配置中的 plugin.worker_endpoint 无效");
    }
    return config;
}

}  // namespace dcp
