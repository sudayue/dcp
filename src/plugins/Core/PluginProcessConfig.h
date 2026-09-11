/**
 * @file PluginProcessConfig.h
 * @brief ModelHost 与 PluginHost 共用的进程配置
 */

#ifndef DCP_PLUGINS_CORE_PLUGIN_PROCESS_CONFIG_H
#define DCP_PLUGINS_CORE_PLUGIN_PROCESS_CONFIG_H

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>

#include "Log/LogConfig.h"
#include "plugins/PluginConstants.h"

namespace dcp {

/** @brief 两类 Plugin Host 共用的完整进程配置 */
struct PluginProcessConfig
{
    std::string packageDir;
    std::string listenEndpoint;
    std::string advertiseEndpoint;
    std::string workerEndpoint;
    std::string pluginDbPath;
    std::uint32_t protocolVersion = kPluginProtocolVersion;
    std::size_t maxRunning = 0;  ///< 0 表示使用包内声明
    std::size_t maxQueued = 0;   ///< 0 表示使用包内声明
    std::size_t workerThreads = 4;
    std::chrono::milliseconds heartbeatInterval{5000};
    std::chrono::milliseconds shutdownTimeout{5000};
    log::LogConfig logging;
};

/**
 * @brief 从 YAML 读取 Plugin 进程默认配置
 *
 * YAML 可只提供部分字段，CLI/实例参数随后做显式覆盖；因此本函数只校验
 * 已提供 endpoint 的自身格式以及不依赖覆盖顺序的标量合同。
 *
 * @throws std::runtime_error 文件不可读、字段类型或取值无效
 */
PluginProcessConfig LoadPluginProcessConfig(const std::filesystem::path& path);

/**
 * @brief 校验已完成 YAML 与 CLI 合并的 Plugin 进程配置
 *
 * 服务模式必须成对提供 listen/advertise endpoint；advertise 与 Worker endpoint
 * 必须是其他进程可连接的固定地址，不能使用端口 0 或通配主机。
 *
 * @throws std::runtime_error 配置合同不满足
 */
void ValidatePluginProcessConfig(const PluginProcessConfig& config);

/**
 * @brief 宿主进程配置路径回退
 *
 * 默认相对路径 config/dcp.yaml 不存在且安装前缀下存在 /opt/dcp/conf/dcp.yaml 时，
 * 返回安装前缀路径；否则原样返回。ModelHost 与 PluginHost 共用，消除两处手写回退。
 */
std::string ResolvePluginHostConfigPath(const std::string& configPath);

}  // namespace dcp

#endif  // DCP_PLUGINS_CORE_PLUGIN_PROCESS_CONFIG_H
