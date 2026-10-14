#ifndef DCP_PLUGINS_FAST_ACOUSTIC_CONFIGURATION_H
#define DCP_PLUGINS_FAST_ACOUSTIC_CONFIGURATION_H

#include <cstddef>
#include <filesystem>

#include "plugins/framework/execution/InputSnapshotWriter.h"

namespace dcp::plugin {
struct PluginProcessOptions;

/** @brief 已准备断面插件的实例策略；不包含环境或业务合成配置。 */
struct FastAcousticConfiguration
{
    std::size_t solverThreads = 1;
    std::size_t maxWorkBytes = 256 * 1024 * 1024;
    InputSnapshotOptions snapshots;
};

/** @brief 读取部署路径和线程数；执行与诊断额度固定在代码，YAML 未知/退役项明确失败。 */
FastAcousticConfiguration ReadFastAcousticConfiguration(
    const PluginProcessOptions& options, const std::filesystem::path& configPath
);
}  // namespace dcp::plugin
#endif  // DCP_PLUGINS_FAST_ACOUSTIC_CONFIGURATION_H
