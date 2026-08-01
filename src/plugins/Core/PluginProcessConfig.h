/**
 * @file PluginProcessConfig.h
 * @brief 插件进程（Model/Host）共用 YAML 配置适配器
 */

#ifndef DCP_PLUGINS_CORE_PLUGIN_PROCESS_CONFIG_H
#define DCP_PLUGINS_CORE_PLUGIN_PROCESS_CONFIG_H

#include <filesystem>
#include <optional>
#include <string>

#include "Log/LogConfig.h"

namespace dcp {

/** @brief 插件进程共用配置（ModelHost 与 PluginHost 共享） */
struct PluginProcessConfig
{
    std::optional<std::string> workerEndpoint;
    std::optional<std::string> pluginDbPath;
    log::LogConfig logging;
};

/**
 * @brief 从 YAML 构建类型化插件进程配置
 * @param path YAML 配置文件路径
 * @return 插件进程配置
 * @throws std::runtime_error 配置类型或取值无效时抛出
 */
PluginProcessConfig LoadPluginProcessConfig(const std::filesystem::path& path);

}  // namespace dcp

#endif  // DCP_PLUGINS_CORE_PLUGIN_PROCESS_CONFIG_H
