#include "HttpRoute.h"

#include <map>
#include <utility>

#include "contracts/PluginContract.h"

namespace dcp {
namespace {
constexpr std::string_view kPluginsPrefix = "/api/dcp/v4/plugins/";
const std::map<std::string_view, HttpAction> kExactRoutes{
    {"/status", HttpAction::kProbe},
    {"/api/dcp/v4/metrics", HttpAction::kMetrics},
    {"/api/dcp/v4/plugins", HttpAction::kListPlugins}
};

HttpRouteError NotFound()
{
    return {404, "not_found", "接口路径不存在", {}};
}

std::variant<HttpRoute, HttpRouteError> CheckMethod(HttpRoute route, std::string_view method)
{
    const bool post = route.action == HttpAction::kInvokePlugin;
    if ((post && method == "POST") || (!post && (method == "GET" || method == "HEAD"))) {
        return route;
    }
    return HttpRouteError{405, "method_not_allowed", "该接口不支持此 HTTP 方法", post ? "POST" : "GET, HEAD"};
}
}  // namespace

std::variant<HttpRoute, HttpRouteError> ResolveHttpRoute(std::string_view method, std::string_view path)
{
    HttpRoute route;
    const auto exact = kExactRoutes.find(path);
    if (exact != kExactRoutes.end()) {
        route.action = exact->second;
        return CheckMethod(std::move(route), method);
    }
    if (path.substr(0, kPluginsPrefix.size()) == kPluginsPrefix) {
        const auto suffix = path.substr(kPluginsPrefix.size());
        const auto separator = suffix.find('/');
        const auto pluginId = suffix.substr(0, separator);
        if (pluginId.empty() || pluginId.size() > kMaxPluginIdBytes) {
            return NotFound();
        }
        if (separator == std::string_view::npos) {
            route.action = HttpAction::kDescribePlugin;
        } else {
            if (suffix.substr(separator + 1) != "calculate") {
                return NotFound();
            }
            route.action = HttpAction::kInvokePlugin;
        }
        route.pluginId = pluginId == "acoustic" ? "dcp.acoustic" : std::string(pluginId);
        return CheckMethod(std::move(route), method);
    }
    return NotFound();
}

}  // namespace dcp
