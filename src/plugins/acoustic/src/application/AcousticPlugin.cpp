#include "acoustic_plugin/AcousticPlugin.h"

#include <memory>
#include <utility>

#include "AcousticConfiguration.h"
#include "execution/PreparedFieldExecutor.h"
#include "plugins/framework/application/PluginHostApp.h"
#include "prepared_field/FieldWireFormat.h"

namespace dcp::plugin {
PluginDefinition AcousticDescriptor(std::string digest)
{
    PluginDefinition descriptor;
    descriptor.release = {"dcp.acoustic", DCP_ACOUSTIC_PLUGIN_VERSION, std::move(digest)};
    descriptor.displayName = "Bellhop 已准备断面";
    descriptor.operations = {
        {std::string(acoustic_plugin::kSolvePreparedFieldOperation), PayloadEncoding::kJson, PayloadEncoding::kBinary,
         PluginOperationKind::kCompute, PluginOperationVisibility::kPublic}
    };
    descriptor.limits = {
        1, 63, 64 * 1024 * 1024, acoustic_plugin::kMaxPreparedFieldInputBytes, prepared_field::kMaxFieldResultBytes
    };
    return descriptor;
}

void ValidateAcousticConfiguration(const PluginProcessOptions& options, const std::filesystem::path& configPath)
{
    static_cast<void>(ReadAcousticConfiguration(options, configPath));
}

LoadedPlugin CreateAcousticPlugin(
    PluginDefinition descriptor, const PluginProcessOptions& options, const std::filesystem::path& configPath
)
{
    auto executor = std::make_unique<PreparedFieldExecutor>(ReadAcousticConfiguration(options, configPath));
    auto* ownedExecutor = executor.get();
    return LoadedPlugin{
        std::move(descriptor),
        std::move(executor),
        {},
        [ownedExecutor](std::chrono::steady_clock::time_point deadline) { return ownedExecutor->Drain(deadline); }
    };
}
}  // namespace dcp::plugin