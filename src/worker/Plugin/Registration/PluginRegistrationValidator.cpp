/**
 * @file Registration/PluginRegistrationValidator.cpp
 * @brief Plugin 注册请求静态字段校验实现
 */

#include "PluginRegistrationValidator.h"

#include <algorithm>
#include <charconv>
#include <cctype>
#include <optional>
#include <string>
#include <vector>

#include <arpa/inet.h>

#include "Identity/Uuid.h"
#include "Protocol/PluginDescriptorValidation.h"
#include "Protocol/ProtocolValidation.h"
#include "plugins/PluginConstants.h"

namespace dcp {
namespace {

bool IsValidDnsHostname(const std::string& host)
{
    if (host.empty() || host.size() > 253 || host.front() == '.' || host.back() == '.') {
        return false;
    }
    const bool numericLike = std::all_of(host.begin(), host.end(), [](unsigned char character) {
        return std::isdigit(character) != 0 || character == '.';
    });
    if (numericLike) {
        return false;
    }
    std::size_t labelStart = 0;
    while (labelStart < host.size()) {
        const std::size_t labelEnd = host.find('.', labelStart);
        const std::size_t end = labelEnd == std::string::npos ? host.size() : labelEnd;
        const std::size_t labelLength = end - labelStart;
        if (labelLength == 0 || labelLength > 63 || host[labelStart] == '-' || host[end - 1] == '-') {
            return false;
        }
        for (std::size_t index = labelStart; index < end; ++index) {
            const unsigned char character = static_cast<unsigned char>(host[index]);
            if (std::isalnum(character) == 0 && character != '-') {
                return false;
            }
        }
        labelStart = end + 1;
    }
    return true;
}

bool IsValidAdvertisedHost(const std::string& host, bool isBracketed)
{
    if (isBracketed) {
        in6_addr address{};
        return inet_pton(AF_INET6, host.c_str(), &address) == 1 && !IN6_IS_ADDR_UNSPECIFIED(&address);
    }
    if (host.find(':') != std::string::npos) {
        return false;
    }
    in_addr address{};
    if (inet_pton(AF_INET, host.c_str(), &address) == 1) {
        return address.s_addr != htonl(INADDR_ANY);
    }
    return IsValidDnsHostname(host);
}

}  // namespace

std::optional<int> ExtractValidPluginEndpointPort(const std::string& endpoint)
{
    const std::size_t separator = endpoint.rfind(':');
    if (separator == std::string::npos || separator == 0 || separator + 1 >= endpoint.size()) {
        return std::nullopt;
    }
    std::string host = endpoint.substr(0, separator);
    const bool isBracketed = host.front() == '[' || host.back() == ']';
    if (isBracketed) {
        if (host.size() < 3 || host.front() != '[' || host.back() != ']') {
            return std::nullopt;
        }
        host = host.substr(1, host.size() - 2);
    }
    if (!IsValidAdvertisedHost(host, isBracketed)) {
        return std::nullopt;
    }
    int port = -1;
    const std::string portText = endpoint.substr(separator + 1);
    const auto parseResult = std::from_chars(portText.data(), portText.data() + portText.size(), port);
    if (parseResult.ec != std::errc{} || parseResult.ptr != portText.data() + portText.size() || port <= 0 ||
        port > 65535) {
        return std::nullopt;
    }
    return port;
}

bool IsValidRegistrationRequest(const dcp::worker::v1::RegisterPluginRequest& request)
{
    if (!IsValidRouteKey(request.route_key()) || !IsValidUuid(request.instance_id()) ||
        request.rpc_endpoint().size() > kMaxPluginEndpointBytes ||
        !ExtractValidPluginEndpointPort(request.rpc_endpoint()).has_value() ||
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
