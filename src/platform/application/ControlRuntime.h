#ifndef DCP_PLATFORM_APPLICATION_CONTROL_RUNTIME_H
#define DCP_PLATFORM_APPLICATION_CONTROL_RUNTIME_H

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>

#include "ExecutionRuntime.h"
#include "PlatformOptions.h"
#include "api/HttpGateway.h"
#include "api/HttpServer.h"
#include "job/JobRegistry.h"
#include "job/JobService.h"
#include "job/NodeExecutionClient.h"
#include "job/TaskControlRpc.h"
#include "node/NodeControlRpc.h"
#include "node/NodeProbeClient.h"
#include "node/NodeService.h"
#include "projection/NodeProjection.h"
#include "projection/RuntimeDb.h"

namespace dcp {

/** @brief application 内部的完整控制能力；构造不启动后台任务或开放监听。
 * 借用本地执行及公共数据能力至整代排空。跨域停止顺序由 PlatformGeneration 维护。
 */
class ControlRuntime final
{
public:
    ControlRuntime(
        const PlatformOptions& options, const std::string& instanceId, std::shared_ptr<storage::FileStore> files,
        HttpGatewayQueries queries, NodeExecutionService* localExecution, NodeExecutionRpc* localPublication
    );
    ~ControlRuntime();
    void RegisterServices(brpc::Server& server, bool registerSharedTaskServices = true);
    /** @brief 装配借用共享功能适配器，寿命覆盖整代通信排空。 */
    TaskControlRpc& TaskTransport() noexcept;
    void Start();
    void StartHttp(int port);
    void SetReady();
    /** @brief 关闭 HTTP/Job 准入；任务状态、取消及执行报告端口仍然可用。 */
    void CloseAdmissions();
    /** @brief 停止新任务树和请求根树取消；与 Close 的北向准入关闭分别表达。 */
    void CloseTasks();
    void DrainJobs();
    bool WaitTasksDrained(TaskTimePoint deadline);
    void JoinHttp();
    /** @brief 报告会话与监听排空后，停止节点目录及投影。 */
    void StopServices();
    ExecutionControlPorts ExecutionPorts();
    bool IsNodeRegistered(const std::string& endpoint) const;
    std::uint64_t LocalDispatchCount() const;

private:
    NodeServiceOptions MakeNodeOptions(NodeServiceOptions options);
    TaskExecutionPort MakeExecutionPort();
    TaskControlRpc::PrepareDispatch MakeChildDispatch();
    NodeProbeFunction MakeProbePort();
    HttpGatewayQueries MakeQueries(HttpGatewayQueries queries);
    bool MatchesLocalTarget(const NodeDispatchTarget& target) const;
    bool CancelExecution(
        const NodeDispatchTarget& target, const std::string& taskId, execution_contract::ExecutionCode reason
    );

    const std::string m_instanceId;
    const std::string m_endpoint;
    NodeExecutionService* const m_localExecution;
    NodeExecutionRpc* const m_localPublication;
    TaskStream m_streams;
    std::atomic<std::uint64_t> m_localDispatches{0};
    std::unique_ptr<RuntimeDb> m_projection;
    ExecutionControlChannels m_controlChannels;
    NodeExecutionClient m_nodeClient;
    NodeProbeClient m_nodeProbe;
    NodeService m_nodes;
    NodeProjection m_nodeProjection;
    JobResultStore m_results;
    JobRegistry m_jobs;
    TaskCoordinator m_coordinator;
    JobService m_dispatcher;
    // HTTP 处理器借用 Gateway；先排空并析构 HTTP，再释放业务服务与 Gateway。
    HttpGateway m_gateway;
    HttpServer m_http;
    NodeControlRpc m_controlRpc;
    TaskControlRpc m_childControlRpc;
};

}  // namespace dcp
#endif  // DCP_PLATFORM_APPLICATION_CONTROL_RUNTIME_H
