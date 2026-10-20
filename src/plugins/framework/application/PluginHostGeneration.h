#ifndef DCP_PLUGINS_FRAMEWORK_APPLICATION_PLUGIN_HOST_GENERATION_H
#define DCP_PLUGINS_FRAMEWORK_APPLICATION_PLUGIN_HOST_GENERATION_H

#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include "PluginHostApp.h"

namespace dcp {
class TaskStream;
class TaskInvocationClient;
class RegistrationSession;
namespace storage {
class FileStore;
}
namespace plugin {
class PluginRuntime;
class PluginTaskEndpoint;

/** @brief 插件一次启动的稳定资源所有者，维护装配、退出确认和通信收尾。
 * 借用 App 的 options/creator 至整代析构；Start/Drain 由 App 串行协调。
 * Drain 超期保留整代，不能销毁仍被执行、数据或通信借用的对象。
 */
class PluginHostGeneration final
{
public:
    PluginHostGeneration(
        const PluginProcessOptions& options, const PluginCreator& creator, std::shared_ptr<PluginShutdown> shutdown
    );
    ~PluginHostGeneration();
    PluginHostGeneration(const PluginHostGeneration&) = delete;
    PluginHostGeneration& operator=(const PluginHostGeneration&) = delete;
    /** @brief 新代装配、启动监听及登记；失败仍须 Drain，error 保存具体原因。 */
    bool Start(std::string& error);
    /** @brief 监听已启动后等待本代登记；无 Platform 连接时即就绪，中断或期限返回 false。 */
    bool WaitForReady(std::chrono::steady_clock::time_point deadline, std::function<bool()> interrupted);
    /** @brief 保留报告通道至退出确认，按首次绝对期限排空；false 保留整代。 */
    bool Drain();
    /** @brief 从本代唯一配置投影展示状态；不保存另一份装配事实。 */
    PluginHostStatus Status() const;

private:
    enum class CommunicationStop
    {
        kNotStarted,
        kPending,
        kSucceeded,
        kFailed
    };
    const PluginProcessOptions& m_options;
    const PluginCreator& m_creator;
    std::shared_ptr<storage::FileStore> m_files;
    std::shared_ptr<TaskStream> m_streams;
    std::shared_ptr<TaskInvocationClient> m_nodeClient;
    std::unique_ptr<RegistrationSession> m_registration;
    std::shared_ptr<Plugin> m_plugin;
    std::unique_ptr<PluginRuntime> m_runtime;
    std::unique_ptr<PluginTaskEndpoint> m_endpoint;
    std::shared_ptr<PluginShutdown> m_shutdown;
    std::mutex m_communicationMutex;
    std::condition_variable m_communicationCondition;
    CommunicationStop m_communicationStop = CommunicationStop::kNotStarted;
    std::thread m_communicationThread;
    bool m_pluginResourcesDrained = false;
};
}  // namespace plugin
}  // namespace dcp
#endif
