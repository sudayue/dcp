/** @brief 可重复的测试实例广告；纯核心消费者不引入 UUID 库或传输依赖。 */
#ifndef DCP_TEST_SUPPORT_PLUGIN_ADVERTISEMENT_TEST_SUPPORT_H
#define DCP_TEST_SUPPORT_PLUGIN_ADVERTISEMENT_TEST_SUPPORT_H

#include <functional>
#include <iomanip>
#include <sstream>
#include <string>

#include "PluginRegistrationTestSupport.h"
#include "contracts/PluginRegistration.h"

namespace dcp::test {
inline PluginAdvertisement AdvertisePublication(PluginAdvertisement advertisement)
{
    if (advertisement.maxLiveSessions == 0) {
        return EnableAllOperations(std::move(advertisement));
    }
    return advertisement;
}

inline PluginInstanceAdvertisement AdvertisePlugin(
    PluginAdvertisement descriptor, const std::string& identity, std::size_t index = 0
)
{
    const auto processIdentity = identity + ":" + std::to_string(index) + ":" + descriptor.contract.release.pluginId +
                                 ":" + descriptor.contract.release.version + ":" +
                                 std::to_string(descriptor.publishedLimits.maxInputBytes) + ":" +
                                 std::to_string(descriptor.publishedLimits.maxResultBytes);
    const auto hash = std::hash<std::string>{}(processIdentity);
    std::ostringstream uuid;
    uuid << std::hex << std::setfill('0') << std::setw(8) << static_cast<std::uint32_t>(hash) << "-0000-4000-8000-"
         << std::setw(12) << (hash & 0xffffffffffffULL);
    return {
        uuid.str(), "127.0.0.1:" + std::to_string(20000 + index), "测试插件实例",
        AdvertisePublication(std::move(descriptor))
    };
}
}  // namespace dcp::test
#endif  // DCP_TEST_SUPPORT_PLUGIN_ADVERTISEMENT_TEST_SUPPORT_H
