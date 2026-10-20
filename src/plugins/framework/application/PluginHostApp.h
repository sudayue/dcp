/** @file PluginHostApp.h
 * @brief 组合执行器、Runtime、RPC 和注册会话的唯一宿主生命周期。
 */
#ifndef DCP_PLUGINS_FRAMEWORK_APPLICATION_PLUGIN_HOST_APP_H
#define DCP_PLUGINS_FRAMEWORK_APPLICATION_PLUGIN_HOST_APP_H

#include <chrono>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

#include "PluginProcessOptions.h"
#include "contracts/PluginContract.h"
#include "plugins/framework/api/PluginExecutor.h"
#include "plugins/framework/api/WorkflowContext.h"
#include "plugins/framework/execution/PluginShutdown.h"

namespace dcp::plugin {

class PluginHostGeneration;

/** @brief 具体加载器交付的有效实现描述与独占执行器。 */
struct LoadedPlugin
{
    PluginDefinition descriptor;
    std::unique_ptr<PluginExecutor> executor;
    std::unique_ptr<PluginWorkflowExecutor> workflow{};
    /** @brief 随执行器交给运行时的后台资源排空操作；false 保留运行时及整代。
     * 回调须共享拥有实际后台资源，不能借用执行器裸指针、反向拥有运行时或等待自身执行。
     * 空值表示没有独立后台资源，首次截止和失败重试由拥有执行器的运行时维护。
     */
    std::function<bool(std::chrono::steady_clock::time_point)> drainOwnedResources{};
};

/** @brief 当前已启动进程的发布及实例事实；不参与外部 Model ABI。 */
struct PluginHostStatus
{
    PluginDefinition descriptor;
    std::string instanceId;
    std::string instanceName;
    PluginCapabilities policy;
};

/** @brief 初始化资源的拥有型回调；失败填写 error，不得重入本 App 的 Start/Stop。 */
using PluginLoader = std::function<std::optional<LoadedPlugin>(std::string& error)>;

/** @brief Main 选择具体加载器；本类不扫描包、不拉起其他进程、不识别算法 ABI。 */
class PluginHostApp final
{
public:
    PluginHostApp(PluginProcessOptions options, PluginLoader loader);
    ~PluginHostApp();

    PluginHostApp(const PluginHostApp&) = delete;
    PluginHostApp& operator=(const PluginHostApp&) = delete;

    /** @brief 启动、失败回滚且幂等；停止正在进行时返回失败，成功时清空 error。 */
    bool Start(std::string& error);
    /** @brief 有界观察本代监听和登记就绪；中断查询须有界返回，在锁外执行，不能重入 Start/Stop。
     * 停止会中断观察并等待其借用结束，普通 Start 仍保留异步登记语义。
     */
    bool WaitForReady(std::chrono::steady_clock::time_point deadline, std::function<bool()> interrupted = {});
    /** @brief 关闭接纳并排空 RPC/算法；回调不得调用本方法或销毁 App，排空失败后拒绝重启。 */
    bool Stop();
    /** @brief 等待进程退出请求或运行时故障，不持有生命周期锁。 */
    bool RunUntilAskedToQuit();
    /** @brief 返回当前启动状态副本，未运行时为 std::nullopt。 */
    std::optional<PluginHostStatus> Status() const;
    /** @brief 首次启动前取得停止信号供退出保障持有；重启会更换信号，调用方应更新保障。 */
    std::shared_ptr<PluginShutdown> ShutdownSignal() const;

private:
    enum class State
    {
        kStopped,
        kStarting,
        kRunning,
        kStopping,
    };

    struct Transition
    {
        bool completed = false;
        bool succeeded = false;
        std::string error;
    };

    PluginProcessOptions m_options;
    PluginLoader m_loader;
    mutable std::mutex m_mutex;
    std::condition_variable m_condition;
    State m_state = State::kStopped;
    bool m_cleanupSucceeded = true;
    std::size_t m_readinessWaiters = 0;
    std::shared_ptr<Transition> m_transition;
    std::shared_ptr<Transition> m_stopTransition;
    std::shared_ptr<PluginShutdown> m_shutdown = std::make_shared<PluginShutdown>();
    std::unique_ptr<PluginHostGeneration> m_components;
};

}  // namespace dcp::plugin
#endif  // DCP_PLUGINS_FRAMEWORK_APPLICATION_PLUGIN_HOST_APP_H
