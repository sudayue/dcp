/** @brief 可重复的测试实例广告；纯核心消费者不引入 UUID 库或传输依赖。 */
#ifndef DCP_TEST_SUPPORT_PLUGIN_ADVERTISEMENT_TEST_SUPPORT_H
#define DCP_TEST_SUPPORT_PLUGIN_ADVERTISEMENT_TEST_SUPPORT_H

#include <functional>
#include <iomanip>
#include <sstream>
#include <string>

#include "common/Plugin/PluginDescriptor.h"

namespace dcp::test {
inline PluginInstanceAdvertisement AdvertisePlugin(
    PluginDescriptor descriptor, const std::string& identity, std::size_t index = 0
)
{
    const auto processIdentity = identity + ":" + std::to_string(index) + ":" + descriptor.pluginId + ":" +
                                 descriptor.version + ":" + descriptor.packageDigest + ":" +
                                 std::to_string(descriptor.limits.maxInputBytes) + ":" +
                                 std::to_string(descriptor.limits.maxResultBytes);
    const auto hash = std::hash<std::string>{}(processIdentity);
    std::ostringstream uuid;
    uuid << std::hex << std::setfill('0') << std::setw(8) << static_cast<std::uint32_t>(hash) << "-0000-4000-8000-"
         << std::setw(12) << (hash & 0xffffffffffffULL);
    return {
        uuid.str(), "127.0.0.1:" + std::to_string(20000 + index), "测试插件实例",
        MakePluginAdvertisement(std::move(descriptor))
    };
}
}  // namespace dcp::test
#endif  // DCP_TEST_SUPPORT_PLUGIN_ADVERTISEMENT_TEST_SUPPORT_H
