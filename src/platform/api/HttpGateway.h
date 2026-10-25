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

#include "HttpTypes.h"
#include "contracts/PluginContract.h"
#include "execution/ExecutionTypes.h"
#include "job/JobRegistry.h"
#include "task/TaskTypes.h"

namespace dcp {
class JobService;
class NodeService;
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
    std::function<JobResultSnapshot()> results;
    std::function<NodeTaskDeliverySnapshot()> delivery;
    std::function<bool()> projectionAvailable;
    std::function<bool()> projectionConverged;
    std::function<memory::MemorySnapshot()> memory;
};
class HttpGateway final
{
public:
    /** @brief 借用正式服务和只读端口；同步调用等待完整结果并接管正文及其内存预算。
     */
    HttpGateway(
        NodeService& nodes, JobService& jobs, HttpGatewayQueries queries = {},
        std::chrono::milliseconds timeout = std::chrono::milliseconds(120000),
        std::shared_ptr<memory::MemoryBudget> memoryBudget = {}
    );
    /** @brief 处理已通过 HTTP 边界路由和编码校验的拥有型请求；公开调用移交正文并等待终态。
     * @details request.route 由 ResolveHttpRoute 建立，Gateway 不重复拆分路径或校验 HTTP 方法。
     * 探针由 HttpServer 处理，不进入此业务端口。
     */
    GatewayHttpResponse Handle(GatewayHttpRequest request);

private:
    /** @brief 汇总各模块的只读运维指标；未装配查询时返回零值或 false，不参与调度。 */
    GatewayHttpResponse GetMetrics();
    GatewayHttpResponse InvokePlugin(GatewayHttpRequest& request);
    GatewayHttpResponse ListPlugins(const std::string& pluginId);
    NodeService& m_nodeService;
    JobService& m_jobService;
    HttpGatewayQueries m_queries;
    std::chrono::milliseconds m_timeout;
    std::shared_ptr<memory::MemoryBudget> m_memoryBudget;
};
}  // namespace dcp

#endif  // DCP_PLATFORM_API_HTTP_GATEWAY_H
