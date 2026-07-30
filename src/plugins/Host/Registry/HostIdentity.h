/**
 * @file HostIdentity.h
 * @brief Host Plugin 权威身份值对象
 */

#ifndef DCP_PLUGINS_HOST_REGISTRY_HOST_IDENTITY_H
#define DCP_PLUGINS_HOST_REGISTRY_HOST_IDENTITY_H

#include <cstdint>
#include <string>

namespace dcp {

/**
 * @brief 从 plugin.db 解析出的完整 Host 身份
 */
struct HostIdentity
{
    std::int64_t pluginId = 0;
    std::string pluginType;
    std::string name;
    std::string version;
    std::string routeKey;
};

}  // namespace dcp

#endif  // DCP_PLUGINS_HOST_REGISTRY_HOST_IDENTITY_H
