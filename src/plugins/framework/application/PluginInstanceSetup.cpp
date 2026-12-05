#include "PluginInstanceSetup.h"

#include <algorithm>
#include <limits>
#include <map>
#include <set>
#include <stdexcept>
#include <utility>

#include <nlohmann/json.hpp>

#include "infra/config/RuntimeCompatibility.h"

namespace dcp::plugin {
namespace {
void ApplyLimit(const char* field, const std::optional<std::size_t>& overrideValue, std::size_t& effective)
{
    if (overrideValue) {
        if (*overrideValue > effective) {
            throw std::invalid_argument(
                std::string(field) + " 实例容量覆盖 " + std::to_string(*overrideValue) + " 不得超过发布声明 " +
                std::to_string(effective)
            );
        }
        effective = *overrideValue;
    }
}
}  // namespace

PluginInstanceConfiguration PreparePluginInstance(
    const PluginPublication& plugin, const PluginProcessOptions& options, std::string instanceId
)
{
    const auto& contract = plugin.Contract();
    const auto& published = plugin.PublishedLimits();
    auto limits = published;
    ApplyLimit("maxRunning", options.maxRunning, limits.maxActiveExecutions);
    ApplyLimit("maxQueued", options.maxQueued, limits.maxQueuedTasks);
    ApplyLimit("maxQueuedSize", options.maxQueuedSize, limits.maxQueuedInputBytes);
    ApplyLimit("maxInputSize", options.maxInputSize, limits.maxInputBytes);
    ApplyLimit("maxResultSize", options.maxResultSize, limits.maxResultBytes);
    if (const auto error = limits.Validate()) {
        throw std::invalid_argument(*error);
    }
    if (limits.maxActiveExecutions > std::numeric_limits<std::size_t>::max() - limits.maxQueuedTasks) {
        throw std::invalid_argument("活动数与排队数之和超出实例支持范围");
    }
    PluginInstanceConfiguration setup;
    setup.instanceId = std::move(instanceId);
    setup.instanceName = options.instanceName.empty() ? contract.release.pluginId : options.instanceName;
    auto& execution = setup.execution;
    execution.author.maxActiveExecutions = limits.maxActiveExecutions;
    execution.maxQueuedTasks = limits.maxQueuedTasks;
    execution.maxQueuedInputBytes = limits.maxQueuedInputBytes;
    std::map<std::string, EnabledOperation> operationLimits;
    for (const auto& enabled : options.operationLimits) {
        const auto* operation = FindPluginOperation(contract.operations, enabled.operation.name);
        if (!operation || !(*operation == enabled.operation) || enabled.maxInputBytes == 0 ||
            enabled.maxResultBytes == 0 || enabled.maxInputBytes > published.maxInputBytes ||
            enabled.maxResultBytes > published.maxResultBytes ||
            !operationLimits.emplace(operation->name, enabled).second) {
            throw std::invalid_argument("操作资源合同未知、重复或超过发布上限");
        }
    }
    auto names = options.enabledOperations;
    if (names.empty()) {
        for (const auto& operation : contract.operations) {
            names.push_back(operation.name);
        }
    }
    std::set<std::string> unique;
    for (const auto& name : names) {
        const auto* operation = FindPluginOperation(contract.operations, name);
        if (!operation || !unique.insert(name).second) {
            throw std::invalid_argument("启用操作未知或重复");
        }
        EnabledOperation enabled{*operation, limits.maxInputBytes, limits.maxResultBytes};
        const auto specific = operationLimits.find(name);
        if (specific != operationLimits.end()) {
            enabled.maxInputBytes = std::min(enabled.maxInputBytes, specific->second.maxInputBytes);
            enabled.maxResultBytes = std::min(enabled.maxResultBytes, specific->second.maxResultBytes);
        }
        execution.author.operations.push_back(std::move(enabled));
    }
    execution.maxLiveSessions = options.maxLiveSessions;
    execution.maxRetainedInputBytes = options.maxRetainedInputSize;
    execution.allowedThreads = options.allowedThreads;
    execution.maxCallInputBytes = options.maxCallInputSize;
    execution.maxCallWindow = options.maxCallWindow;
    execution.executionTimeout = options.executionTimeout;
    execution.shutdownTimeout = options.shutdownTimeout;
    if (const auto error = execution.Validate(plugin)) {
        throw std::invalid_argument(*error);
    }
    if (setup.instanceName.empty() || setup.instanceName.size() > kMaxPluginInstanceNameBytes ||
        std::any_of(setup.instanceName.begin(), setup.instanceName.end(), [](unsigned char value) {
            return value < 32 || value == 127;
        })) {
        throw std::invalid_argument("实例名称为空、过长或含控制字符");
    }
    return setup;
}
nlohmann::json DescribePluginInstance(
    const PluginPublication& plugin, const PluginProcessOptions& options, const PluginInstanceConfiguration& setup
)
{
    const auto& release = plugin.Contract().release;
    const auto& execution = setup.execution;
    nlohmann::json operations = nlohmann::json::array();
    nlohmann::json effectiveOperations = nlohmann::json::array();
    std::size_t maxInputSize = 0;
    std::size_t maxResultSize = 0;
    for (const auto& operation : execution.author.operations) {
        operations.push_back(operation.operation.name);
        effectiveOperations.push_back(
            {{"name", operation.operation.name},
             {"max_input_size", operation.maxInputBytes},
             {"max_result_size", operation.maxResultBytes}}
        );
        maxInputSize = std::max(maxInputSize, operation.maxInputBytes);
        maxResultSize = std::max(maxResultSize, operation.maxResultBytes);
    }
    nlohmann::json description = {
        {"runtime_compatibility", dcp::DescribeRuntimeCompatibility()},
        {"adapter", options.adapter},
        {"plugin_id", release.pluginId},
        {"version", release.version},
        {"instance_name", setup.instanceName},
        {"instance_id", setup.instanceId},
        {"endpoint", options.endpoint},
        {"platform_endpoint", options.platformEndpoint},
        {"execution_timeout", std::chrono::duration_cast<std::chrono::seconds>(execution.executionTimeout).count()},
        {"shutdown_timeout", options.shutdownTimeout.count()},
        {"log_file", options.logFile},
        {"enabled_operations", std::move(operations)},
        {"effective_operations", std::move(effectiveOperations)},
        {"max_running", execution.author.maxActiveExecutions},
        {"max_result_size", maxResultSize},
        {"limits",
         {{"max_running", execution.author.maxActiveExecutions},
          {"max_queued", execution.maxQueuedTasks},
          {"max_queued_size", execution.maxQueuedInputBytes},
          {"max_input_size", maxInputSize},
          {"max_result_size", maxResultSize}}}
    };
    if (setup.instanceId.empty()) {
        description.erase("instance_id");
    }
    for (const auto& [key, value] : options.instanceDescription) {
        if (!description.contains(key)) {
            description[key] = value;
        }
    }
    description["description_inputs"] = nlohmann::json::array();
    for (const auto& input : options.descriptionInputs) {
        description["description_inputs"].push_back(std::filesystem::absolute(input).lexically_normal().string());
    }
    return description;
}
}  // namespace dcp::plugin
