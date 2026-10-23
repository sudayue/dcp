#include "PluginInstanceSetup.h"

#include <algorithm>
#include <limits>
#include <map>
#include <set>
#include <stdexcept>
#include <utility>

#include "infra/memory/MemoryBudget.h"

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
    const Plugin& plugin, const PluginProcessOptions& options, std::string instanceId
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
    execution.maxActiveExecutions = limits.maxActiveExecutions;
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
        execution.operations.push_back(std::move(enabled));
    }
    execution.maxLiveSessions = options.maxLiveSessions;
    execution.maxRetainedInputBytes = options.maxRetainedInputSize;
    execution.allowedThreads = options.allowedThreads;
    execution.memoryBudget = options.memoryBudget;
    execution.workingMemoryBytes = options.workingMemoryBytes;
    execution.workingMemoryIncludesInputAndResult = options.workingMemoryIncludesInputAndResult;
    execution.maxCallInputBytes = options.maxCallInputSize;
    execution.maxCallWindow = options.maxCallWindow;
    execution.executionTimeout = options.executionTimeout;
    execution.shutdownTimeout = options.shutdownTimeout;
    if (options.managedMemoryBytes != 0) {
        std::size_t protectedBytes = execution.workingMemoryBytes;
        if (!execution.workingMemoryIncludesInputAndResult) {
            for (const auto& operation : execution.operations) {
                if (operation.maxInputBytes > std::numeric_limits<std::size_t>::max() - execution.workingMemoryBytes ||
                    operation.maxResultBytes > (std::numeric_limits<std::size_t>::max() - execution.workingMemoryBytes -
                                                operation.maxInputBytes) /
                                                   2) {
                    throw std::invalid_argument("插件最大任务的内存包络溢出");
                }
                protectedBytes = std::max(
                    protectedBytes,
                    execution.workingMemoryBytes + operation.maxInputBytes + 2 * operation.maxResultBytes
                );
            }
        }
        // 每个活动任务独立持有包络；普通预取和快照不得耗尽并发执行的保底。
        if (protectedBytes > std::numeric_limits<std::size_t>::max() / execution.maxActiveExecutions) {
            throw std::invalid_argument("插件并发执行的内存包络溢出");
        }
        protectedBytes *= execution.maxActiveExecutions;
        constexpr std::size_t kTransportReserve = 4 * 1024 * 1024;
        if (protectedBytes > std::numeric_limits<std::size_t>::max() - kTransportReserve ||
            options.managedMemoryBytes <= protectedBytes + kTransportReserve) {
            throw std::invalid_argument("插件受管内存必须容纳 max_running 个最大执行包络及必要通信余量");
        }
        if (execution.memoryBudget &&
            (execution.memoryBudget->Limit() != options.managedMemoryBytes ||
             execution.memoryBudget->Snapshot().protectedBytes != protectedBytes + kTransportReserve)) {
            throw std::invalid_argument("插件进程内存预算与配置额度不一致");
        }
        if (!execution.memoryBudget) {
            execution.memoryBudget =
                std::make_shared<memory::MemoryBudget>(options.managedMemoryBytes, protectedBytes + kTransportReserve);
        }
    }
    if (const auto error = plugin.ValidateConfiguration(execution)) {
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
}  // namespace dcp::plugin
