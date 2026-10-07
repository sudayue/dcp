/** @brief 北向 v2 HTTP 适配；元数据使用头字段，业务字节保持原样。 */
#ifndef DCP_PLATFORM_RPC_HTTP__HTTP_GATEWAY_H
#define DCP_PLATFORM_RPC_HTTP__HTTP_GATEWAY_H

#include <chrono>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "common/Execution/ExecutionContract.h"
#include "runtime/job/JobResultStore.h"

namespace dcp {
class HttpServer;
class JobService;
class WorkerService;
struct GatewayHttpRequest
{
    std::string method;
    std::string path;
    std::string query;
    std::string_view body;
    std::vector<std::pair<std::string, std::string>> headers;
    std::chrono::steady_clock::time_point receivedAt = std::chrono::steady_clock::now();
};
struct GatewayHttpResponse
{
    int status = 200;
    std::string contentType = "application/json";
    std::string body;
    std::vector<std::pair<std::string, std::string>> headers;
    std::unique_ptr<JobResultLease> result;
};
class HttpGateway final
{
public:
    /** @brief 借用正式服务和存储；调用方在停止 HTTP/下载后才销毁它们。 */
    HttpGateway(WorkerService& workers, JobService& jobs, JobResultStore& results);
    /** @brief 在 Server 启动前注册所有 v2 路由；下载持有读取租约。 */
    void RegisterRoutes(HttpServer& server);
    GatewayHttpResponse Handle(const GatewayHttpRequest& request);

private:
    GatewayHttpResponse SubmitJob(const GatewayHttpRequest& request, const std::string& pluginId);
    GatewayHttpResponse SubmitInvocation(
        execution_contract::ExecutionInvocation invocation, std::chrono::steady_clock::time_point receivedAt
    );
    GatewayHttpResponse QueryJob(const std::string& jobId);
    GatewayHttpResponse ReadResult(const std::string& jobId);
    GatewayHttpResponse ListPlugins(const std::string& pluginId);
    WorkerService& m_workerService;
    JobService& m_jobService;
    JobResultStore& m_resultStore;
};
}  // namespace dcp

#endif  // DCP_PLATFORM_RPC_HTTP__HTTP_GATEWAY_H
