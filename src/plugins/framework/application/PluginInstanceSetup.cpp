#include "PluginInstanceSetup.h"

#include <algorithm>
#include <limits>
#include <map>
#include <stdexcept>
#include <utility>

namespace dcp::plugin {
namespace {
void ApplyLimit(const char* field, const std::optional<std::size_t>& overrideValue, std::size_t& declared)
{
    if (overrideValue) {
        if (*overrideValue > declared) {
            throw std::invalid_argument(
                std::string(field) + " 实例容量覆盖 " + std::to_string(*overrideValue) + " 不得超过发布声明 " +
                std::to_string(declared)
            );
        }
        declared = *overrideValue;
    }
}

PluginCapacity ConfigureLimits(const PluginDefinition& descriptor, const PluginProcessOptions& options)
{
    auto limits = descriptor.limits;
    ApplyLimit("maxRunning", options.maxRunning, limits.maxRunning);
    ApplyLimit("maxQueued", options.maxQueued, limits.maxQueued);
    ApplyLimit("maxQueuedSize", options.maxQueuedSize, limits.maxQueuedSize);
    ApplyLimit("maxInputSize", options.maxInputSize, limits.maxInputSize);
    ApplyLimit("maxResultSize", options.maxResultSize, limits.maxResultSize);
    return limits;
}

}  // namespace

PluginInstanceConfiguration PreparePluginInstance(
    PluginDefinition definition, const PluginProcessOptions& options, std::string instanceId
)
{
    PluginInstanceConfiguration setup;
    setup.advertisement.definition = std::move(definition);
    setup.instanceId = std::move(instanceId);
    setup.instanceName =
        options.instanceName.empty() ? setup.advertisement.definition.release.pluginId : options.instanceName;
    const auto limits = ConfigureLimits(setup.advertisement.definition, options);
    setup.advertisement.capabilities.maxRunning = limits.maxRunning;
    if (limits.maxRunning > std::numeric_limits<std::size_t>::max() - limits.maxQueued) {
        throw std::invalid_argument("运行数与排队数之和超出实例支持范围");
    }
    auto enabled = options.enabledOperations;
    if (enabled.empty()) {
        for (const auto& operation : setup.advertisement.definition.operations) {
            enabled.push_back(operation.name);
        }
    }
    std::map<std::string, PluginOperationCapability> capabilities;
    for (const auto& capability : options.operationCapabilities) {
        if (!FindPluginOperation(setup.advertisement.definition.operations, capability.operation) ||
            capability.maxInputSize == 0 || capability.maxResultSize == 0 ||
            capability.maxInputSize > setup.advertisement.definition.limits.maxInputSize ||
            capability.maxResultSize > setup.advertisement.definition.limits.maxResultSize ||
            !capabilities.emplace(capability.operation, capability).second) {
            throw std::invalid_argument("操作资源合同未知、重复或超过完整发布总额");
        }
    }
    for (const auto& operation : enabled) {
        PluginOperationCapability capability{operation, limits.maxInputSize, limits.maxResultSize};
        const auto declared = capabilities.find(operation);
        if (declared != capabilities.end()) {
            capability.maxInputSize = std::min(capability.maxInputSize, declared->second.maxInputSize);
            capability.maxResultSize = std::min(capability.maxResultSize, declared->second.maxResultSize);
        }
        setup.advertisement.capabilities.enabledOperations.push_back(std::move(capability));
    }
    const bool enablesWorkflow = setup.Enables(PluginOperationKind::kWorkflow);
    setup.advertisement.capabilities.maxLiveSessions =
        enablesWorkflow ? options.maxLiveSessions
                        : std::min(options.maxLiveSessions, limits.maxRunning + limits.maxQueued);

    if (const auto error = setup.advertisement.Validate()) {
        throw std::invalid_argument(*error);
    }
    // 名称可由 plugin_id 派生，最终值在创建资源前接纳一次。
    if ((setup.instanceName.empty() || setup.instanceName.size() > kMaxPluginInstanceNameBytes ||
         std::any_of(setup.instanceName.begin(), setup.instanceName.end(), [](unsigned char value) {
             return value < 32 || value == 127;
         }))) {
        throw std::invalid_argument("实例名称为空、过长或含控制字符");
    }
    if (enablesWorkflow && options.platformEndpoint.empty()) {
        throw std::invalid_argument("Workflow 宿主必须配置本机 Platform endpoint");
    }
    setup.limits = limits;
    setup.maxRetainedInputSize = options.maxRetainedInputSize;
    setup.allowedThreads = options.allowedThreads;
    setup.maxCallInputSize = options.maxCallInputSize;
    setup.maxCallWindow = options.maxCallWindow;
    setup.executionTimeout = options.executionTimeout;
    setup.shutdownTimeout = options.shutdownTimeout;
    return setup;
}
}  // namespace dcp::plugin
