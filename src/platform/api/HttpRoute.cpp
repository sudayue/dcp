#include "HttpRoute.h"

#include <map>
#include <stdexcept>
#include <utility>

#include "HttpTypes.h"
#include "contracts/PluginContract.h"

namespace dcp {
namespace {
constexpr std::string_view kPluginsPrefix = "/api/dcp/v4/plugins/";
const std::map<std::string_view, HttpAction> kExactRoutes{
    {"/api/dcp/v4/status", HttpAction::kProbe},
    {"/api/dcp/v4/metrics", HttpAction::kMetrics},
    {"/api/dcp/v4/plugins", HttpAction::kListPlugins}
};

HttpRouteError NotFound()
{
    return {404, HttpErrorCode::kNotFound, "接口路径不存在", {}};
}

std::variant<HttpRoute, HttpRouteError> CheckMethod(HttpRoute route, std::string_view method)
{
    const bool post = route.action == HttpAction::kInvokePlugin;
    if ((post && method == "POST") || (!post && (method == "GET" || method == "HEAD"))) {
        return route;
    }
    return HttpRouteError{
        405, HttpErrorCode::kMethodNotAllowed, "该接口不支持此 HTTP 方法", post ? "POST" : "GET, HEAD"
    };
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
    if (!path.starts_with(kPluginsPrefix)) {
        return NotFound();
    }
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

std::optional<execution_contract::PayloadEncoding> ParseHttpPayloadEncoding(std::string_view normalized) noexcept
{
    using execution_contract::PayloadEncoding;
    if (normalized == "application/json" || normalized == "application/json; charset=utf-8" ||
        normalized == "application/json;charset=utf-8") {
        return PayloadEncoding::kJson;
    }
    if (normalized == "application/x-protobuf") {
        return PayloadEncoding::kProtobuf;
    }
    if (normalized == "application/octet-stream") {
        return PayloadEncoding::kBinary;
    }
    if (normalized == "application/cbor") {
        return PayloadEncoding::kCbor;
    }
    return std::nullopt;
}

std::string_view HttpContentType(execution_contract::PayloadEncoding encoding)
{
    using execution_contract::PayloadEncoding;
    switch (encoding) {
        case PayloadEncoding::kJson:
            return "application/json";
        case PayloadEncoding::kProtobuf:
            return "application/x-protobuf";
        case PayloadEncoding::kBinary:
            return "application/octet-stream";
        case PayloadEncoding::kCbor:
            return "application/cbor";
        case PayloadEncoding::kUnspecified:
            break;
    }
    throw std::logic_error("结果编码未指定或未知");
}

}  // namespace dcp
