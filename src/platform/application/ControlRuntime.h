#ifndef DCP_PLATFORM_APPLICATION_CONTROL_RUNTIME_H
#define DCP_PLATFORM_APPLICATION_CONTROL_RUNTIME_H

#include <memory>
#include <optional>
#include <string>

#include "CombinedTaskRpc.h"
#include "ExecutionPorts.h"
#include "PlatformOptions.h"
#include "api/HttpGateway.h"
#include "api/HttpServer.h"
#include "job/JobRegistry.h"
#include "job/JobService.h"
#include "node/NodeControlRpc.h"
#include "node/NodeProbeClient.h"
#include "node/NodeService.h"
#include "task/TaskControlRpc.h"
#include "task/TaskCoordinator.h"
#include "task/TaskPublication.h"

namespace dcp {
/** @brief 拥有控制角色的正式组件；完整构造后接线，不解释业务规则或协议字段。
 * 跨角色只借用本代固定端口；PlatformGeneration 串行协调启动、关闭与真实排空。
 */
struct ControlStorage
{
    std::shared_ptr<storage::FileStore> input;
    std::shared_ptr<storage::FileStore> results;
};
class ControlRuntime final
{
public:
    ControlRuntime(
        const PlatformOptions& options, const std::string& instanceId, ControlStorage files, HttpGatewayQueries queries,
        std::optional<LocalExecutionPorts> local = std::nullopt
    );
    ~ControlRuntime();
    void RegisterServices(brpc::Server& server, bool registerSharedTaskServices = true);
    /** @brief 共享协议处理器借用至 Server 排空；不向业务调用暴露 RPC 对象。 */
    TaskRpcHandlers SharedTaskHandlers() noexcept;
    void Start();
    void StartHttp(int port);
    void SetReady();
    void CloseAdmissions();
    void CloseTasks();
    void DrainJobs();
    bool WaitTasksDrained(TaskTimePoint deadline);
    void JoinHttp();
    /** @brief RPC、HTTP和最终报告排空后停止目录通知。 */
    void StopServices();
    /** @brief 仅用于 combined；control-only 在交付回调前抛出 logic_error。 */
    ExecutionControlPorts MakeLocalExecutionPorts();
    bool IsNodeRegistered(const std::string& endpoint) const;
    std::uint64_t LocalDispatchCount() const;
    /** @brief 捕获控制端接受的节点及插件报告；不读取本机插件目录。 */
    std::vector<NodeSnapshot> CaptureSnapshot() const;
    /**
     * @brief 启动前装配节点通知，固定保留报告清理和通道退役，再绑定可选投影通知。
     * @param projectionChanged 目录变化时的投影回调；可为空，捕获的资源须存活至节点目录停止。
     * @note 节点会话退役时先 DiscardReport，再 RetireNode；重复装配替换投影回调，保留固定通知。
     */
    void ConfigureNodeNotifications(std::function<void()> projectionChanged);

private:
    NodeProbeFunction MakeProbePort();
    HttpGatewayQueries MakeQueries(HttpGatewayQueries queries);
    const std::string m_instanceId;
    const std::optional<LocalExecutionPorts> m_local;
    // 声明顺序维持正式组件的借用寿命；通知在所有接收者构造后绑定。
    NodeProbeClient m_probe;
    NodeService m_nodes;
    TaskPublication m_publication;
    TaskCoordinator m_coordinator;
    JobRegistry m_jobs;
    JobService m_dispatcher;
    HttpGateway m_gateway;
    HttpServer m_http;
    NodeControlRpc m_controlRpc;
    TaskControlRpc m_taskRpc;
};
}  // namespace dcp
#endif  // DCP_PLATFORM_APPLICATION_CONTROL_RUNTIME_H
