/** @brief 北向 v4 URI 调用适配；业务正文保持原样，发布及预算由平台选择。 */
#ifndef DCP_PLATFORM_API_HTTP_GATEWAY_H
#define DCP_PLATFORM_API_HTTP_GATEWAY_H

#include <chrono>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "contracts/ExecutionContract.h"
#include "execution/ExecutionTypes.h"
#include "job/JobResultStore.h"
#include "job/TaskTypes.h"

namespace dcp {
class HttpServer;
class JobService;
class NodeService;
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
/** @brief 本地任务载荷缓存的运维值，不参与任务准入或路由。 */
struct PlatformPayloadStatistics
{
    /// 已登记载荷及预留容量，单位字节。
    std::size_t cachedSize = 0;
    std::size_t reservedSize = 0;
    std::size_t registeredFiles = 0;
    std::size_t activeReads = 0;
};
/** @brief 各职责的只读查询能力，装配层保证借用覆盖 HTTP 排空。 */
struct HttpGatewayQueries
{
    std::function<TaskCoordinatorSnapshot()> tasks;
    std::function<PlatformPayloadStatistics()> payload;
    std::function<JobResultStoreSnapshot()> results;
    std::function<NodeTaskDeliverySnapshot()> delivery;
    std::function<bool()> projectionAvailable;
    std::function<bool()> projectionConverged;
};
class HttpGateway final
{
public:
    /** @brief 借用正式服务和只读端口；结果下载通过 JobService 校验状态与保留期。
     * @param maxResultSize 完整成功结果的字节上限。
     */
    HttpGateway(
        NodeService& nodes, JobService& jobs, HttpGatewayQueries queries = {},
        std::chrono::milliseconds timeout = std::chrono::milliseconds(120000),
        std::size_t maxResultSize = 256 * 1024 * 1024
    );
    /** @brief 在 Server 启动前注册所有 v4 路由；下载持有读取租约。 */
    void RegisterRoutes(HttpServer& server);
    GatewayHttpResponse Handle(const GatewayHttpRequest& request);

private:
    GatewayHttpResponse SubmitJob(
        const GatewayHttpRequest& request, const std::string& pluginId, const std::string& operation
    );
    GatewayHttpResponse SubmitInvocation(
        execution_contract::ExecutionCall invocation, std::chrono::steady_clock::time_point receivedAt
    );
    GatewayHttpResponse QueryJob(const std::string& jobId);
    GatewayHttpResponse ReadResult(const std::string& jobId);
    GatewayHttpResponse ListPlugins(const std::string& pluginId);
    NodeService& m_nodeService;
    JobService& m_jobService;
    HttpGatewayQueries m_queries;
    std::chrono::milliseconds m_timeout;
    std::size_t m_maxResultSize;
};
}  // namespace dcp

#endif  // DCP_PLATFORM_API_HTTP_GATEWAY_H
