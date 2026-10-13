#ifndef DCP_PLUGINS_ACOUSTIC_ACOUSTIC_CONFIGURATION_H
#define DCP_PLUGINS_ACOUSTIC_ACOUSTIC_CONFIGURATION_H

#include <chrono>
#include <cstddef>
#include <filesystem>

namespace dcp::plugin {
struct PluginProcessOptions;

/** @brief 已准备断面插件的实例策略；不包含环境或业务合成配置。 */
struct AcousticConfiguration
{
    std::size_t solverThreads = 1;
    std::size_t maxWorkBytes = 256 * 1024 * 1024;
    bool snapshotEnabled = true;
    std::filesystem::path snapshotDirectory = "data/acoustic_snapshots";
    std::size_t snapshotQueueBytes = 64 * 1024 * 1024;
    std::size_t snapshotDiskBytes = 1024 * 1024 * 1024;
    std::chrono::seconds snapshotRetention{3600};
};

/** @brief 读取并校验固定单求解、线程和快照额度；拒绝已移除的业务配置。 */
AcousticConfiguration ReadAcousticConfiguration(
    const PluginProcessOptions& options, const std::filesystem::path& configPath
);
}  // namespace dcp::plugin
#endif  // DCP_PLUGINS_ACOUSTIC_ACOUSTIC_CONFIGURATION_H