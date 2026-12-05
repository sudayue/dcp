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

#include "PluginProcessMain.h"
#include "PluginProcessOptions.h"
#include "contracts/PluginContract.h"
#include "plugins/framework/api/PluginExecutionContext.h"
#include "plugins/framework/execution/HostedExecution.h"
#include "plugins/framework/execution/PluginShutdown.h"

namespace dcp::process {
class ManagedProcess;
}

namespace dcp::plugin {

class PluginHostGeneration;

/** @brief 当前运行代的注册事实与实例身份；不保存第二份配置。 */
struct PluginHostStatus
{
    PluginAdvertisement advertisement;
    std::string instanceId;
    std::string instanceName;
};

/** @brief Main 选择具体加载器；本类不扫描包、不拉起其他进程、不识别算法 ABI。 */
class PluginHostApp final
{
public:
    PluginHostApp(
        PluginProcessOptions options, HostPluginCreator creator, process::ManagedProcess* management = nullptr
    );
    ~PluginHostApp();

    PluginHostApp(const PluginHostApp&) = delete;
    PluginHostApp& operator=(const PluginHostApp&) = delete;

    /** @brief 启动、失败回滚且幂等；停止正在进行时返回失败，成功时清空 error。 */
    bool Start(std::string& error);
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
    process::ManagedProcess* m_management;
    HostPluginCreator m_creator;
    mutable std::mutex m_mutex;
    std::condition_variable m_condition;
    State m_state = State::kStopped;
    bool m_cleanupSucceeded = true;
    std::shared_ptr<Transition> m_transition;
    std::shared_ptr<Transition> m_stopTransition;
    std::shared_ptr<PluginShutdown> m_shutdown = std::make_shared<PluginShutdown>();
    std::unique_ptr<PluginHostGeneration> m_components;
};

}  // namespace dcp::plugin
#endif  // DCP_PLUGINS_FRAMEWORK_APPLICATION_PLUGIN_HOST_APP_H
