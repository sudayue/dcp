#ifndef DCP_PLATFORM_APPLICATION_PLATFORM_EXECUTION_RUNTIME_H
#define DCP_PLATFORM_APPLICATION_PLATFORM_EXECUTION_RUNTIME_H

#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "CombinedTaskRpc.h"
#include "ExecutionPorts.h"
#include "PlatformOptions.h"
#include "contracts/ExecutionCall.h"
#include "contracts/ExecutionState.h"
#include "execution/ExecutionControlClient.h"
#include "execution/ExecutionPublication.h"
#include "execution/NodeExecutionRpc.h"
#include "execution/NodeExecutionService.h"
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
/** @brief application 内部的执行能力组合；先绑定控制端，随后才允许启动或注册 RPC 服务。
 * 所有方法由整代所有者串行调用。任务和端口的借用覆盖真实排空，停止失败时必须保留本对象。
 */
class PlatformExecutionRuntime final
{
public:
    PlatformExecutionRuntime(const PlatformOptions& options, const std::string& instanceId);
    ~PlatformExecutionRuntime();
    /** @brief 启动前绑定本地控制能力，只能绑定一次。 */
    void BindControl(ExecutionControlPorts ports);
    /** @brief 启动前建立拥有型远端控制客户端、会话和子调用代理，只能绑定一次。 */
    void BindRemoteControl(const PlatformOptions& options);
    void RegisterServices(brpc::Server& server, bool registerSharedTaskServices = true);
    /** @brief 控制绑定完成后的装配借用，寿命覆盖整代通信排空。 */
    TaskRpcHandlers SharedTaskHandlers() noexcept;
    void StartPlugins();
    void StartTasks();
    void SetReady();
    void StartSession();
    /** @brief 撤销准确退出实例的路由，将本机监督确认交给执行账本。 */
    void ConfirmPluginExit(std::string_view instanceId);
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
    LocalExecutionPorts MakeLocalPorts();
    /** @brief 远端控制绑定的生产者解析端口；本地控制角色由控制能力提供解析。 */
    std::size_t PluginChannelCount() const;
    std::vector<execution_contract::ExecutionState> ExecutionStates() const;
    TaskInvocationClient& ChildProxy();
    /** @brief 直接捕获本机存活插件，不等待节点报告被控制端接收。 */
    NodeSnapshot CaptureSnapshot();
    /** @brief 启动前绑定运维变化通知，回调寿命覆盖插件目录停止。 */
    void ConfigureProjection(std::function<void()> changed);

private:
    struct RemoteControl;
    PluginServiceOptions MakeServiceOptions();
    void ConfigureControl(ExecutionControlPorts ports);

    std::function<void()> m_projectionChanged;
    const std::string m_instanceId;
    const NodeSessionOptions m_sessionOptions;
    const std::size_t m_maxInputSize;
    ExecutionControlChannels m_controlChannels;
    PluginDirectory m_plugins;
    // 会话及代理先于其借用者声明，析构时晚于插件服务和任务服务释放。
    std::unique_ptr<RemoteControl> m_remoteControl;
    std::unique_ptr<NodeSession> m_nodeSession;
    PluginService m_pluginService;
    NodeExecutionService m_tasks;
    PluginRegistrationRpc m_registrationRpc;
    ExecutionPublication m_publication;
    NodeExecutionRpc m_executionRpc;
    std::unique_ptr<PluginInvocationRpc> m_childRpc;
};
}  // namespace dcp
#endif  // DCP_PLATFORM_APPLICATION_PLATFORM_EXECUTION_RUNTIME_H
