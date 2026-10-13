#include "acoustic_plugin/AcousticPlugin.h"

#include <algorithm>
#include <memory>
#include <stdexcept>
#include <utility>

#include "AcousticConfiguration.h"
#include "acoustic_protocol/AcousticProtocol.h"
#include "calculation/AcousticWorkflow.h"
#include "execution/AcousticExecutor.h"
#include "infra/config/YamlReader.h"
#include "plugins/framework/application/PluginHostApp.h"

namespace dcp::plugin {
using execution_contract::PayloadEncoding;

namespace {
bool HasCalculationOperation(const PluginProcessOptions& options)
{
    return options.enabledOperations.empty() ||
           std::find(options.enabledOperations.begin(), options.enabledOperations.end(), "calculate") !=
               options.enabledOperations.end();
}
}  // namespace

PluginDefinition AcousticDescriptor(std::string digest)
{
    PluginDefinition descriptor;
    descriptor.release.pluginId = "dcp.acoustic";
    descriptor.displayName = "内置完整声学";
    descriptor.release.version = DCP_ACOUSTIC_PLUGIN_VERSION;
    descriptor.release.packageDigest = std::move(digest);
    descriptor.operations = {
        {std::string(acoustic_plugin::kCalculateOperation), PayloadEncoding::kJson, PayloadEncoding::kProtobuf,
         PluginOperationKind::kWorkflow, PluginOperationVisibility::kPublic},
        {std::string(acoustic_plugin::kSolveSectionOperation), PayloadEncoding::kProtobuf, PayloadEncoding::kProtobuf,
         PluginOperationKind::kCompute, PluginOperationVisibility::kInternal}
    };
    descriptor.limits = {
        1, 63, 64 * 1024 * 1024, acoustic::kMaxSectionMessageBytes, acoustic::kMaxCalculationResultBytes
    };
    return descriptor;
}

void ValidateAcousticConfiguration(const PluginProcessOptions& options, const std::filesystem::path& configPath)
{
    if (!HasCalculationOperation(options)) {
        return;
    }
    if (configPath.empty()) {
        throw std::invalid_argument("启用calculate必须提供含datasets的实例config");
    }
    static_cast<void>(ReadAcousticDataCatalog(YamlReader(configPath.string()), configPath));
}

LoadedPlugin CreateAcousticPlugin(
    PluginDefinition descriptor, const PluginProcessOptions& options, const std::filesystem::path& configPath
)
{
    std::unique_ptr<PluginWorkflowExecutor> workflow;
    if (HasCalculationOperation(options)) {
        if (configPath.empty()) {
            throw std::invalid_argument("启用calculate必须提供含datasets的实例config");
        }
        auto catalog = ReadAcousticDataCatalog(dcp::YamlReader(configPath.string()), configPath);
        AcousticWorkflowOptions workflowOptions;
        workflowOptions.maxCallWindow = std::min<std::size_t>(4, options.maxCallWindow);
        workflowOptions.maxInputMemorySize = std::min(options.maxCallInputSize, options.maxRetainedInputSize);
        const dcp::YamlReader reader(configPath.string());
        reader.Fill("calculation_result_memory_size", workflowOptions.maxResultMemorySize);
        workflow = std::make_unique<AcousticWorkflow>(
            dcp::PluginRelease{
                descriptor.release.pluginId, descriptor.release.version, descriptor.release.packageDigest
            },
            std::move(catalog), workflowOptions
        );
    }
    return LoadedPlugin{std::move(descriptor), std::make_unique<AcousticSectionExecutor>(), std::move(workflow)};
}
}  // namespace dcp::plugin
