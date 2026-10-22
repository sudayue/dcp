/** @brief 完整实例广告的本机驻留估算；只消费合同值，不管理预算或运行生命周期。 */
#ifndef DCP_CONTRACTS_PLUGIN_MEMORY_H
#define DCP_CONTRACTS_PLUGIN_MEMORY_H

#include <cstddef>
#include <limits>
#include <string>

#include "PluginRegistration.h"

namespace dcp {
/** @brief 包含值结构、动态容器容量和字符串容量；溢出返回 size_t 最大值，供边界拒绝。 */
inline std::size_t PluginInstanceMemoryBytes(
    const PluginAdvertisement& advertisement, const std::string& instanceId, const std::string& rpcEndpoint,
    const std::string& instanceName
)
{
    std::size_t bytes = sizeof(PluginInstanceAdvertisement);
    const auto add = [&bytes](std::size_t count) {
        bytes = count > std::numeric_limits<std::size_t>::max() - bytes ? std::numeric_limits<std::size_t>::max()
                                                                        : bytes + count;
    };
    const auto& contract = advertisement.contract;
    add(instanceId.capacity());
    add(rpcEndpoint.capacity());
    add(instanceName.capacity());
    add(advertisement.displayName.capacity());
    add(contract.release.pluginId.capacity());
    add(contract.release.version.capacity());
    add(contract.operations.capacity() * sizeof(PluginOperation));
    add(advertisement.enabledOperations.capacity() * sizeof(EnabledOperation));
    for (const auto& operation : contract.operations) {
        add(operation.name.capacity());
    }
    for (const auto& operation : advertisement.enabledOperations) {
        add(operation.operation.name.capacity());
    }
    return bytes;
}

inline std::size_t PluginInstanceMemoryBytes(const PluginInstanceAdvertisement& instance)
{
    return PluginInstanceMemoryBytes(
        instance.advertisement, instance.instanceId, instance.rpcEndpoint, instance.instanceName
    );
}

inline std::size_t PluginInstancesMemoryBytes(const std::vector<PluginInstanceAdvertisement>& instances)
{
    const auto maximum = std::numeric_limits<std::size_t>::max();
    const auto slots = instances.capacity() * sizeof(PluginInstanceAdvertisement);
    if (slots > maximum - sizeof(instances)) {
        return maximum;
    }
    std::size_t bytes = sizeof(instances) + slots;
    for (const auto& instance : instances) {
        const auto count = PluginInstanceMemoryBytes(instance);
        if (count == maximum) {
            return maximum;
        }
        // vector 已覆盖全部元素槽位，单元素估算只补充槽位之外的容量。
        const auto dynamicBytes = count - sizeof(PluginInstanceAdvertisement);
        if (dynamicBytes > maximum - bytes) {
            return maximum;
        }
        bytes += dynamicBytes;
    }
    return bytes;
}
}  // namespace dcp
#endif  // DCP_CONTRACTS_PLUGIN_MEMORY_H
