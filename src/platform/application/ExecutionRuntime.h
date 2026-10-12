#ifndef DCP_PLATFORM_APPLICATION_EXECUTION_RUNTIME_H
#define DCP_PLATFORM_APPLICATION_EXECUTION_RUNTIME_H

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "PlatformOptions.h"
#include "execution/ExecutionControlClient.h"
#include "execution/NodeExecutionRpc.h"
#include "execution/NodeExecutionService.h"
#include "execution/PluginClient.h"
#include "execution/PluginDirectory.h"
#include "execution/PluginInvocationRpc.h"
#include "execution/PluginRegistrationRpc.h"
#include "execution/PluginService.h"
#include "node/NodeControlClient.h"
#include "node/NodeSession.h"
#include "transport/TaskInvocationClient.h"

namespace brpc {
class Server;
}
namespace dcp {

/** @brief 同一控制端提供的登记、授权、执行报告和子调用能力；借用覆盖整代排空。 */
struct ExecutionControlPorts
{
    NodeSessionPorts registration;
    std::function<std::string()> controlIdentity;
    execution_contract::TaskExecutionAuthorizer authorize;
    NodeExecutionService::ExecutionReportPort report;
    execution_contract::ChildInvokePort invoke;
    PluginInvocationRpc::PrepareChildStream prepareChildStream;
    std::function<bool(const std::string&, const std::string&)> cancelChild;
};

/** @brief application 内部的执行能力组合；先绑定控制端，随后才允许启动或注册 RPC 服务。
 * 所有方法由整代所有者串行调用。任务和端口的借用覆盖真实排空，停止失败时必须保留本对象。
 */
class ExecutionRuntime final
{
public:
    ExecutionRuntime(const PlatformOptions& options, const std::string& instanceId);
    ~ExecutionRuntime();
    /** @brief 启动前绑定本地控制能力，只能绑定一次。 */
    void BindControl(ExecutionControlPorts ports);
    /** @brief 启动前建立拥有型远端控制客户端、会话和子调用代理，只能绑定一次。 */
    void BindRemoteControl(const PlatformOptions& options);
    void RegisterServices(brpc::Server& server);
    void StartPlugins();
    void StartTasks();
    void SetReady();
    void StartSession();
    /** @brief 关闭执行准入；查询、取消及真实退出报告继续可用。 */
    void CloseAdmissions();
    void CloseInvocations();
    bool DrainTasks(node_execution::TimePoint deadline);
    /** @brief 最终退出报告结束后关闭代理全部准入，等待实际 RPC 和回调尾部。 */
    bool DrainControlProxy(node_execution::TimePoint deadline);
    /** @brief 监听及任务借用排空后停止报告和插件目录；会话仍存活至本对象析构。 */
    void StopServices();
    /** @brief 装配借用；调用方不得在绑定完成及启动前执行任务。 */
    NodeExecutionService& Tasks() noexcept;
    /** @brief combined 的进程内转发装配借用，寿命覆盖控制任务及全部流尾部。 */
    PluginClient& PluginTransport() noexcept;
    /** @brief 远端控制绑定的生产者解析端口；本地控制角色由控制能力提供解析。 */
    std::size_t PluginChannelCount() const;
    std::vector<execution_contract::ExecutionState> ExecutionStates() const;
    TaskInvocationClient& ChildProxy();

private:
    struct RemoteControl;
    PluginClientOptions MakeClientOptions(const PlatformOptions& options);
    PluginServiceOptions MakeServiceOptions();
    void ConfigureControl(ExecutionControlPorts ports);
    void RequireBound() const;

    const std::string m_instanceId;
    const NodeSessionOptions m_sessionOptions;
    const std::size_t m_maxInputBytes;
    bool m_controlBound = false;
    ExecutionControlChannels m_controlChannels{ExecutionControlDestination::kPlugin};
    PluginDirectory m_plugins;
    PluginClient m_pluginClient;
    // 会话及代理先于其借用者声明，析构时晚于插件服务和任务服务释放。
    std::unique_ptr<RemoteControl> m_remoteControl;
    std::unique_ptr<NodeSession> m_nodeSession;
    PluginService m_pluginService;
    NodeExecutionService m_tasks;
    PluginRegistrationRpc m_registrationRpc;
    NodeExecutionRpc m_executionRpc;
    std::unique_ptr<PluginInvocationRpc> m_childRpc;
};

}  // namespace dcp
#endif  // DCP_PLATFORM_APPLICATION_EXECUTION_RUNTIME_H
