/**
 * @file Registration/PluginRegistrationValidator.cpp
 * @brief Plugin 注册请求静态字段校验实现
 */

#include "PluginRegistrationValidator.h"

#include <algorithm>
#include <optional>
#include <string>
#include <vector>

#include "Identity/Uuid.h"
#include "Protocol/PluginDescriptorValidation.h"
#include "Protocol/ProtocolValidation.h"
#include "plugins/PluginConstants.h"

namespace dcp {

bool IsValidRegistrationRequest(const dcp::worker::v1::RegisterPluginRequest& request)
{
    if (!IsValidRouteKey(request.route_key()) || !IsValidUuid(request.instance_id()) ||
        request.rpc_endpoint().empty() || request.rpc_endpoint().size() > kMaxPluginEndpointBytes ||
        request.protocol_version() != kPluginProtocolVersion || request.plugin_version().empty() ||
        request.plugin_version().size() > kMaxPluginVersionBytes || request.metadata_digest().empty() ||
        request.metadata_digest().size() > kMaxPluginMetadataDigestBytes) {
        return false;
    }

    if (!request.has_plugin_descriptor() || !IsValidPluginDescriptor(request.plugin_descriptor()) ||
        request.model_info_json().size() > kMaxPluginModelInfoBytes) {
        return false;
    }
    const auto& descriptor = request.plugin_descriptor();
    const std::vector<std::string> capabilities = ListPluginCapabilities(descriptor);
    if (capabilities.size() > kMaxPluginAlgorithms) {
        return false;
    }
    if (!std::all_of(capabilities.begin(), capabilities.end(),
                     [](const std::string& capability) { return capability.size() <= kMaxPluginAlgorithmBytes; })) {
        return false;
    }
    const std::optional<std::string> expectedRouteKey = BuildPluginRouteKey(descriptor);
    if (!expectedRouteKey.has_value() || request.route_key() != *expectedRouteKey) {
        return false;
    }
    return descriptor.type() == dcp::v1::PLUGIN_TYPE_HOST ? request.model_info_json().empty()
                                                          : !request.model_info_json().empty();
}

bool IsValidRouteAndInstance(const std::string& routeKey, const std::string& instanceId)
{
    return IsValidRouteKey(routeKey) && IsValidUuid(instanceId);
}

}  // namespace dcp
