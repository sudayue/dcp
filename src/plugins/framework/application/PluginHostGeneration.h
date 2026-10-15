#ifndef DCP_PLUGINS_FRAMEWORK_APPLICATION_PLUGIN_HOST_GENERATION_H
#define DCP_PLUGINS_FRAMEWORK_APPLICATION_PLUGIN_HOST_GENERATION_H

#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include "PluginHostApp.h"

namespace brpc {
class Server;
}
namespace dcp {
class TaskInvocationClient;
class TaskStream;
class RegistrationSession;
namespace storage {
class FileStore;
}
namespace plugin {
class PluginRuntime;
class PluginRuntimeRpc;
class ExecutionTracker;
class PluginTaskSubscription;

/** @brief 插件一次启动的稳定资源所有者，维护装配、退出确认和通信收尾。
 * 借用 App 的 options/loader 至整代析构；Start/Drain 由 App 串行协调。
 * Drain 超期保留整代，不能销毁仍被执行、数据或通信借用的对象。
 */
class PluginHostGeneration final
{
public:
    PluginHostGeneration(
        const PluginProcessOptions& options, const PluginLoader& loader, std::shared_ptr<PluginShutdown> shutdown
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
    /** @brief 借用本代冻结状态；App 在生命周期锁内复制，不跨代保存引用。 */
    const PluginHostStatus& Status() const noexcept;

private:
    enum class CommunicationStop
    {
        kNotStarted,
        kPending,
        kSucceeded,
        kFailed
    };
    const PluginProcessOptions& m_options;
    const PluginLoader& m_loader;
    std::shared_ptr<storage::FileStore> m_files;
    std::shared_ptr<TaskStream> m_streams;
    std::unique_ptr<PluginRuntime> m_runtime;
    std::shared_ptr<TaskInvocationClient> m_subtasks;
    std::shared_ptr<ExecutionTracker> m_executions;
    std::unique_ptr<PluginRuntimeRpc> m_rpc;
    std::unique_ptr<RegistrationSession> m_registration;
    std::unique_ptr<PluginTaskSubscription> m_subscription;
    std::unique_ptr<brpc::Server> m_server;
    PluginHostStatus m_status;
    std::shared_ptr<PluginShutdown> m_shutdown;
    std::function<bool(std::chrono::steady_clock::time_point)> m_drainOwnedResources;
    bool m_ownedResourcesDrained = false;
    bool m_serverStarted = false;
    std::mutex m_communicationMutex;
    std::condition_variable m_communicationCondition;
    CommunicationStop m_communicationStop = CommunicationStop::kNotStarted;
    std::thread m_communicationThread;
};
}  // namespace plugin
}  // namespace dcp
#endif
