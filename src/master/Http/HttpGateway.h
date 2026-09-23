/**
 * @file HttpGateway.h
 * @brief Master 北向 HTTP 网关（cpp-httplib + nlohmann/json）
 *
 * route_key 直接从 URL 路径解析；旧同步计算入口的顶层 id 仅在本网关转换为 plugin_id
 * 并解析 route_key。同步计算与异步任务均经 JobService；目录查询由 WorkerService 只读提供。
 * 网关不拥有 Job/Worker/Plugin 任何状态，只负责 method/path 分发、JSON parse/serialize、
 * legacy 适配、JobService 调用与 HTTP 响应组装。
 */

#ifndef DCP_MASTER_HTTP_HTTP_GATEWAY_H
#define DCP_MASTER_HTTP_HTTP_GATEWAY_H

#include <string>

namespace dcp {

class HttpServer;
class JobService;
class WorkerService;

/** @brief 传输无关的北向 HTTP 请求视图 */
struct GatewayHttpRequest
{
    std::string method;  ///< 大写 HTTP 方法（GET/POST/...）
    std::string path;    ///< URL 路径（不含 query string）
    std::string query;   ///< 原始 query string（不含 '?'）
    std::string body;    ///< 原始请求体
};

/** @brief 传输无关的北向 HTTP 响应视图 */
struct GatewayHttpResponse
{
    int status = 200;                              ///< HTTP 状态码
    std::string contentType = "application/json";  ///< Content-Type
    std::string body;                              ///< 响应体；同步成功时为插件结果原文
};

/**
 * @class HttpGateway
 * @brief 将北向 HTTP 请求分发到作业管理模块
 *
 * 响应 JSON 逐字段复刻原 protobuf JSON 合同：省略默认值字段、int64 输出为十进制字符串、
 * 枚举输出枚举名、snake_case 键名。
 */
class HttpGateway final
{
public:
    HttpGateway(WorkerService& workerService, JobService& jobService);

    /**
     * @brief 将全部北向路由注册到 HTTP server
     * @param server 北向 HTTP server；httplib 类型细节收敛在本实现文件
     * @note 必须在 server.Start 之前调用
     */
    void RegisterRoutes(HttpServer& server);

    /**
     * @brief 处理一次北向 HTTP 请求：method/path 分发 → 业务调用 → JSON 响应
     * @param request 传输无关的请求视图
     * @return HTTP 状态码与 JSON 响应体
     */
    GatewayHttpResponse Handle(const GatewayHttpRequest& request);

private:
    GatewayHttpResponse HandleSubmitJob(const GatewayHttpRequest& request);
    GatewayHttpResponse HandleCalculate(const GatewayHttpRequest& request);
    GatewayHttpResponse HandleQueryJob(const GatewayHttpRequest& request);
    GatewayHttpResponse HandleListPlugins();

    WorkerService& m_workerService;
    JobService& m_jobService;
};

}  // namespace dcp

#endif  // DCP_MASTER_HTTP_HTTP_GATEWAY_H
