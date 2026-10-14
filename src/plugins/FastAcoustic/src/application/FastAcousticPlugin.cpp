#include "FastAcousticPlugin/FastAcousticPlugin.h"

#include <memory>
#include <utility>

#include "FastAcousticConfiguration.h"
#include "execution/FastAcousticExecutor.h"
#include "execution/FastAcousticResult.h"
#include "plugins/framework/application/PluginHostApp.h"

namespace dcp::plugin {
PluginDefinition FastAcousticDescriptor(std::string digest)
{
    PluginDefinition descriptor;
    descriptor.release = {"dcp.acoustic", DCP_FAST_ACOUSTIC_PLUGIN_VERSION, std::move(digest)};
    descriptor.displayName = "Bellhop 已准备断面";
    descriptor.operations = {
        {std::string(fast_acoustic_plugin::kFastAcousticOperation), PayloadEncoding::kJson, PayloadEncoding::kBinary,
         PluginOperationKind::kCompute, PluginOperationVisibility::kPublic}
    };
    descriptor.limits = {
        1, 63, 64 * 1024 * 1024, fast_acoustic_plugin::kMaxFastAcousticInputBytes, fast_acoustic::kMaxFieldResultBytes
    };
    return descriptor;
}

LoadedPlugin CreateFastAcousticPlugin(
    PluginDefinition descriptor, const PluginProcessOptions& options, const std::filesystem::path& configPath
)
{
    auto executor = std::make_unique<FastAcousticExecutor>(ReadFastAcousticConfiguration(options, configPath));
    auto* ownedExecutor = executor.get();
    return LoadedPlugin{
        std::move(descriptor),
        std::move(executor),
        {},
        [ownedExecutor](std::chrono::steady_clock::time_point deadline) { return ownedExecutor->Drain(deadline); }
    };
}
}  // namespace dcp::plugin