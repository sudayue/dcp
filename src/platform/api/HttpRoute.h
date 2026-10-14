#ifndef DCP_PLATFORM_API_HTTP_ROUTE_H
#define DCP_PLATFORM_API_HTTP_ROUTE_H

#include <string>
#include <string_view>
#include <variant>

namespace dcp {

/** @brief HTTP v4 完整路径和方法确定的业务动作，不包含插件发布选择。 */
enum class HttpAction
{
    kListPlugins,
    kDescribePlugin,
    kSubmitJob,
    kQueryJob,
    kCancelJob,
    kDownloadResult,
    kMetrics,
    kProbe
};

/** @brief HTTP 边界已校验的拥有型路由，字段不借用 Controller 的存储。
 * @details ResolveHttpRoute 建立以下合法组合：详情拥有 pluginId；提交拥有 pluginId、operation；
 * 查询、取消和结果拥有 jobId；目录、指标和探针不拥有标识字段。其余字段为空。
 * pluginId 已将 acoustic 别名归一为 dcp.acoustic，jobId 为规范化小写 UUID v4。
 */
struct HttpRoute
{
    HttpAction action = HttpAction::kProbe;
    std::string pluginId;
    std::string operation;
    std::string jobId;
};

/** @brief 保留 HTTP v4 错误合同；仅 405 携带非空 Allow 值。 */
struct HttpRouteError
{
    int status = 404;
    std::string code;
    std::string message;
    std::string allow;
};

/** @brief 按原始 URI path 完整匹配 HTTP v4 动作，校验方法、标识符和 UUID。
 * @param method 原生 HTTP 方法名，不转换大小写。
 * @param path 原始 URI path，不含 query；不执行 URL 解码或路径归一化。
 * @return 合法路由，或现有 404/405 错误；405 保留 Allow。
 */
std::variant<HttpRoute, HttpRouteError> ResolveHttpRoute(std::string_view method, std::string_view path);

}  // namespace dcp

#endif  // DCP_PLATFORM_API_HTTP_ROUTE_H
