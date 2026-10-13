#include "AcousticConfiguration.h"

#include <stdexcept>
#include <string>

#include "acoustic_plugin/AcousticPlugin.h"
#include "infra/config/YamlReader.h"
#include "infra/crypto/Sha256.h"
#include "plugins/framework/application/PluginProcessOptions.h"

namespace dcp::plugin {
AcousticConfiguration ReadAcousticConfiguration(
    const PluginProcessOptions& options, const std::filesystem::path& configPath
)
{
    AcousticConfiguration result;
    result.solverThreads = options.allowedThreads;
    crypto::Sha256 snapshotIdentity;
    snapshotIdentity.Update(options.instanceName.data(), options.instanceName.size());
    snapshotIdentity.Update(options.listenEndpoint.data(), options.listenEndpoint.size());
    result.snapshotDirectory /= snapshotIdentity.Finish();
    if (options.maxRunning && *options.maxRunning != 1) {
        throw std::invalid_argument("已准备断面插件 max_running 必须为 1");
    }
    for (const auto& operation : options.enabledOperations) {
        if (operation != acoustic_plugin::kSolvePreparedFieldOperation) {
            throw std::invalid_argument("已准备断面插件不支持操作：" + operation);
        }
    }
    if (!configPath.empty()) {
        const YamlReader reader(configPath);
        for (const auto* removed : {"datasets", "case_timeout", "calculation_result_memory_size"}) {
            if (reader.Contains(removed)) {
                throw std::invalid_argument("已准备断面插件已移除配置：" + std::string(removed));
            }
        }
        reader.Fill("solver_work_size", result.maxWorkBytes);
        reader.Fill("snapshot.enabled", result.snapshotEnabled);
        result.snapshotDirectory = reader.GetOr<std::string>("snapshot.directory", result.snapshotDirectory.string());
        reader.Fill("snapshot.queue_bytes", result.snapshotQueueBytes);
        reader.Fill("snapshot.disk_bytes", result.snapshotDiskBytes);
        auto retentionSeconds = result.snapshotRetention.count();
        reader.Fill("snapshot.retention_seconds", retentionSeconds);
        result.snapshotRetention = std::chrono::seconds(retentionSeconds);
    }
    if (result.solverThreads < 1 || result.solverThreads > 8) {
        throw std::invalid_argument("solver_threads 必须在 1 至 8 范围内");
    }
    if (result.maxWorkBytes == 0 || result.maxWorkBytes > 256 * 1024 * 1024) {
        throw std::invalid_argument("solver_work_size 必须在 1 至 256 MiB 范围内");
    }
    if (result.snapshotEnabled &&
        (result.snapshotDirectory.empty() || result.snapshotQueueBytes == 0 ||
         result.snapshotQueueBytes > 64 * 1024 * 1024 || result.snapshotDiskBytes == 0 ||
         result.snapshotDiskBytes > 1024 * 1024 * 1024 || result.snapshotRetention.count() <= 0 ||
         result.snapshotRetention > std::chrono::hours(1))) {
        throw std::invalid_argument("异步快照目录或额度无效：上限为队列 64 MiB、磁盘 1 GiB、保留 1 小时");
    }
    return result;
}
}  // namespace dcp::plugin
