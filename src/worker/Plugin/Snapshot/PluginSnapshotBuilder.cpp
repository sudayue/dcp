/**
 * @file PluginSnapshotBuilder.cpp
 * @brief Plugin 快照构建模块实现
 */

#include "PluginSnapshotBuilder.h"

#include <algorithm>
#include <utility>

#include "Plugin/PluginKind.h"

namespace dcp {

WorkerPluginProjection PluginSnapshotBuilder::Build(const PluginDirectorySnapshot& directorySnapshot) const
{
    WorkerPluginProjection projection;
    projection.sourceGeneration = directorySnapshot.sourceGeneration;
    projection.plugins.reserve(directorySnapshot.routes.size());
    projection.supportedRouteKeys.reserve(directorySnapshot.routes.size());
    for (const auto& route : directorySnapshot.routes) {
        projection.supportedRouteKeys.push_back(route.routeKey);
        if (route.pluginType.empty()) {
            continue;
        }
        dcp::v1::PluginInstanceSnapshot plugin;
        plugin.set_route_key(route.routeKey);
        plugin.set_plugin_version(route.pluginVersion);
        plugin.set_port(route.port);
        plugin.set_instance_id(route.instanceId);
        plugin.set_advertised_endpoint(route.advertisedEndpoint);
        plugin.set_metadata_digest(route.metadataDigest);
        auto* descriptor = plugin.mutable_plugin_descriptor();
        descriptor->set_plugin_id(route.pluginId);
        if (route.pluginType == kModelPluginType && !route.functions.empty()) {
            descriptor->set_type(dcp::v1::PLUGIN_TYPE_MODEL);
            descriptor->mutable_model()->set_algorithm(route.functions.front());
            plugin.set_model_info_json(route.modelInfo);
        } else if (route.pluginType == kHostPluginType) {
            descriptor->set_type(dcp::v1::PLUGIN_TYPE_HOST);
            for (const auto& function : route.functions) {
                descriptor->mutable_host()->add_capabilities(function);
            }
        }
        projection.plugins.push_back(std::move(plugin));
    }
    std::sort(projection.supportedRouteKeys.begin(), projection.supportedRouteKeys.end());
    projection.supportedRouteKeys.erase(
        std::unique(projection.supportedRouteKeys.begin(), projection.supportedRouteKeys.end()),
        projection.supportedRouteKeys.end());
    return projection;
}

}  // namespace dcp
