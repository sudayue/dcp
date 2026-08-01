/**
 * @file PluginDescriptorValidation.cpp
 * @brief 共享 Plugin 描述符语义校验与路由生成实现
 */

#include "PluginDescriptorValidation.h"

#include <algorithm>

namespace dcp {

bool IsValidPluginDescriptor(const dcp::v1::PluginDescriptor& descriptor)
{
    if (descriptor.plugin_id() <= 0) {
        return false;
    }
    if (descriptor.type() == dcp::v1::PLUGIN_TYPE_MODEL) {
        return descriptor.has_model() && !descriptor.model().algorithm().empty();
    }
    if (descriptor.type() != dcp::v1::PLUGIN_TYPE_HOST || !descriptor.has_host() ||
        descriptor.host().capabilities().empty()) {
        return false;
    }
    return std::all_of(descriptor.host().capabilities().begin(), descriptor.host().capabilities().end(),
                       [](const std::string& capability) { return !capability.empty(); });
}

std::optional<std::string> BuildPluginRouteKey(const dcp::v1::PluginDescriptor& descriptor)
{
    if (!IsValidPluginDescriptor(descriptor)) {
        return std::nullopt;
    }
    const char* prefix = descriptor.type() == dcp::v1::PLUGIN_TYPE_MODEL ? "model/" : "host/";
    return std::string(prefix) + std::to_string(descriptor.plugin_id());
}

std::vector<std::string> ListPluginCapabilities(const dcp::v1::PluginDescriptor& descriptor)
{
    if (!IsValidPluginDescriptor(descriptor)) {
        return {};
    }
    if (descriptor.type() == dcp::v1::PLUGIN_TYPE_MODEL) {
        return {descriptor.model().algorithm()};
    }
    return {descriptor.host().capabilities().begin(), descriptor.host().capabilities().end()};
}

std::optional<std::string> ExtractContractDigest(const dcp::v1::PluginDescriptor& descriptor)
{
    if (!IsValidPluginDescriptor(descriptor)) {
        return std::nullopt;
    }
    return descriptor.contract_digest();
}

std::optional<std::string> ExtractModelInfoJson(const dcp::v1::PluginDescriptor& descriptor)
{
    if (!IsValidPluginDescriptor(descriptor)) {
        return std::nullopt;
    }
    if (descriptor.type() != dcp::v1::PLUGIN_TYPE_MODEL) {
        return std::nullopt;
    }
    return descriptor.model().model_info_json();
}

}  // namespace dcp
