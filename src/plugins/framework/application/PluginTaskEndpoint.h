#ifndef DCP_PLUGINS_FRAMEWORK_APPLICATION_PLUGIN_TASK_ENDPOINT_H
#define DCP_PLUGINS_FRAMEWORK_APPLICATION_PLUGIN_TASK_ENDPOINT_H

#include <chrono>
#include <memory>
#include <string>

#include "PluginHostApp.h"

namespace brpc {
class Server;
}
namespace dcp {
class TaskStream;
namespace plugin {
class PluginRuntime;
class PluginRuntimeRpc;
class PluginTaskDelivery;
/** @brief 拥有任务服务、结果确认和监听；借用运行时至服务真实停止和通信排空。 */
class PluginTaskEndpoint final
{
public:
    PluginTaskEndpoint(
        PluginRuntime& runtime, std::shared_ptr<TaskStream> streams, const PluginProcessOptions& options,
        std::shared_ptr<PluginShutdown> shutdown
    );
    ~PluginTaskEndpoint();
    /** @brief 同时准备监听和结果确认，成功后才能开始登记；部分失败仍保留已注册服务。 */
    bool Start(std::string& error);
    bool IsReady() const noexcept;
    void CloseAdmission();
    bool WaitDrained(std::chrono::milliseconds timeout);
    /** @brief 整代收尾线程在请求及报告排空后调用；停止监听并等待已接纳 RPC。 */
    void StopServer();

private:
    std::unique_ptr<PluginTaskDelivery> m_delivery;
    std::unique_ptr<PluginRuntimeRpc> m_rpc;
    std::unique_ptr<brpc::Server> m_server;
    enum class State
    {
        kPrepared,
        kStarting,
        kListening,
        kReady,
        kStopped
    };
    const std::string m_listenEndpoint;
    const std::size_t m_rpcThreads;
    State m_state = State::kPrepared;
};
}  // namespace plugin
}  // namespace dcp
#endif
