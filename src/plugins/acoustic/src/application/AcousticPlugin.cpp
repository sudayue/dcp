#include "acoustic_plugin/AcousticPlugin.h"

#include <algorithm>
#include <memory>
#include <stdexcept>
#include <utility>

#include "AcousticConfiguration.h"
#include "acoustic/Acoustic.h"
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
AcousticWorkflowOptions ReadWorkflowOptions(const PluginProcessOptions& options, const YamlReader& reader)
{
    AcousticWorkflowOptions result;
    result.maxCallWindow = std::min<std::size_t>(4, options.maxCallWindow);
    result.maxInputMemorySize = std::min(options.maxCallInputSize, options.maxRetainedInputSize);
    reader.Fill("calculation_result_memory_size", result.maxResultMemorySize);
    reader.Fill("case_timeout", result.caseTimeout);
    result.Validate();
    return result;
}
std::size_t ReadSolverWorkSize(const std::filesystem::path& configPath)
{
    auto maximum = acoustic::SolverControl{}.maxWorkSize;
    if (!configPath.empty()) {
        YamlReader(configPath.string()).Fill("solver_work_size", maximum);
    }
    if (maximum == 0) {
        throw std::invalid_argument("声学solver_work_size部署额度必须为正");
    }
    return maximum;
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
    static_cast<void>(ReadSolverWorkSize(configPath));
    if (!HasCalculationOperation(options)) {
        return;
    }
    if (configPath.empty()) {
        throw std::invalid_argument("启用calculate必须提供含datasets的实例config");
    }
    const YamlReader reader(configPath.string());
    static_cast<void>(ReadAcousticDataCatalog(reader, configPath));
    static_cast<void>(ReadWorkflowOptions(options, reader));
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
        const YamlReader reader(configPath.string());
        auto catalog = ReadAcousticDataCatalog(reader, configPath);
        const auto workflowOptions = ReadWorkflowOptions(options, reader);
        workflow = std::make_unique<AcousticWorkflow>(
            dcp::PluginRelease{
                descriptor.release.pluginId, descriptor.release.version, descriptor.release.packageDigest
            },
            std::move(catalog), workflowOptions
        );
    }
    return LoadedPlugin{
        std::move(descriptor), std::make_unique<AcousticSectionExecutor>(ReadSolverWorkSize(configPath)),
        std::move(workflow)
    };
}
}  // namespace dcp::plugin
