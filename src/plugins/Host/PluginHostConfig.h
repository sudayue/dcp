/**
 * @file PluginHostConfig.h
 * @brief PluginHost 进程 YAML 配置适配器
 */

#ifndef DCP_PLUGINS_HOST_PLUGIN_HOST_CONFIG_H
#define DCP_PLUGINS_HOST_PLUGIN_HOST_CONFIG_H

#include <filesystem>
#include <optional>
#include <string>

#include "Log/LogConfig.h"

namespace dcp {

struct PluginHostProcessConfig
{
    std::optional<std::string> workerEndpoint;
    std::optional<std::string> pluginDbPath;
    log::LogConfig logging;
};

/**
 * @brief 从 YAML 构建类型化 PluginHost 配置
 * @param path YAML 配置文件路径
 * @return PluginHost 进程配置
 * @throws std::runtime_error 配置类型或取值无效时抛出
 */
PluginHostProcessConfig LoadPluginHostProcessConfig(const std::filesystem::path& path);

}  // namespace dcp

#endif  // DCP_PLUGINS_HOST_PLUGIN_HOST_CONFIG_H
