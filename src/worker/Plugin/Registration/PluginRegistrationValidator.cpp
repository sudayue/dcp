/**
 * @file Registration/PluginRegistrationValidator.cpp
 * @brief Plugin 注册请求静态字段校验实现
 */

#include "PluginRegistrationValidator.h"

#include <algorithm>
#include <optional>
#include <string>

#include "Identity/Uuid.h"
#include "Plugin/PluginKind.h"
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

    if (!request.has_compatibility_metadata()) {
        return true;
    }
    const auto& metadata = request.compatibility_metadata();
    if (metadata.plugin_type().size() > kMaxPluginTypeBytes ||
        metadata.model_info().size() > kMaxPluginModelInfoBytes ||
        static_cast<std::size_t>(metadata.algorithms_size()) > kMaxPluginAlgorithms) {
        return false;
    }
    const bool algorithmsValid =
        std::all_of(metadata.algorithms().begin(), metadata.algorithms().end(), [](const std::string& algorithm) {
            return !algorithm.empty() && algorithm.size() <= kMaxPluginAlgorithmBytes;
        });
    if (!algorithmsValid) {
        return false;
    }

    const std::optional<PluginKind> pluginKind = ParsePluginKind(metadata.plugin_type());
    if (!pluginKind.has_value()) {
        return false;
    }
    if (*pluginKind == PluginKind::kHost) {
        return metadata.plugin_id() > 0 && metadata.model_info().empty() &&
               request.route_key() == "host/" + std::to_string(metadata.plugin_id());
    }
    return metadata.plugin_id() > 0 && !metadata.model_info().empty() &&
           request.route_key() == "model/" + std::to_string(metadata.plugin_id());
}

bool IsValidRouteAndInstance(const std::string& routeKey, const std::string& instanceId)
{
    return IsValidRouteKey(routeKey) && IsValidUuid(instanceId);
}

}  // namespace dcp
