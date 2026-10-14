#include "FastAcousticConfiguration.h"

#include <stdexcept>
#include <string>

#include "infra/config/YamlReader.h"
#include "infra/crypto/Sha256.h"
#include "plugins/framework/application/PluginProcessOptions.h"

namespace dcp::plugin {
FastAcousticConfiguration ReadFastAcousticConfiguration(
    const PluginProcessOptions& options, const std::filesystem::path& configPath
)
{
    FastAcousticConfiguration result;
    result.solverThreads = options.allowedThreads;
    crypto::Sha256 snapshotIdentity;
    snapshotIdentity.Update(options.instanceName.data(), options.instanceName.size());
    snapshotIdentity.Update(options.listenEndpoint.data(), options.listenEndpoint.size());
    result.snapshots.directory = std::filesystem::path("data/acoustic_snapshots") / snapshotIdentity.Finish();
    if (options.maxRunning || options.maxQueued || options.maxQueuedSize || options.maxInputSize ||
        options.maxResultSize || !options.enabledOperations.empty()) {
        throw std::invalid_argument("FastAcoustic 的操作、并发和输入/结果额度固定在代码，不接受实例覆盖");
    }
    if (!configPath.empty()) {
        const YamlReader reader(configPath);
        reader.RequireKeys(
            {"instance_name", "plugin_db", "listen_endpoint", "advertise_endpoint", "platform_endpoint",
             "solver_threads", "payload_directory", "log_file", "snapshot_directory"}
        );
        result.snapshots.directory =
            reader.GetOr<std::string>("snapshot_directory", result.snapshots.directory.string());
    }
    if (result.solverThreads < 1 || result.solverThreads > 8) {
        throw std::invalid_argument("solver_threads 必须在 1 至 8 范围内");
    }
    if (result.snapshots.directory.empty()) {
        throw std::invalid_argument("snapshot_directory 必须为非空的实例独占目录");
    }
    return result;
}
}  // namespace dcp::plugin
