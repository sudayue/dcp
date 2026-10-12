#ifndef DCP_PLUGINS_FRAMEWORK_EXECUTION_PLUGIN_TASK_SUBSCRIPTION_H
#define DCP_PLUGINS_FRAMEWORK_EXECUTION_PLUGIN_TASK_SUBSCRIPTION_H

#include <chrono>
#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <thread>

namespace dcp {
class TaskStream;
namespace plugin {
class PluginRuntime;
class PluginShutdown;

struct PluginTaskSubscriptionOptions
{
    std::string platformEndpoint;
    std::string pluginEndpoint;
    std::string instanceId;
    std::size_t maxLiveSessions = 64;
    std::chrono::milliseconds fetchWait{30000};
    std::chrono::milliseconds retryBackoff{100};
    std::chrono::milliseconds rpcTimeout{3000};
    std::shared_ptr<PluginShutdown> shutdown;
    /// 登记成功后才领取任务；捕获由整代所有者保活，线程之外不调用。
    std::function<bool()> registered;
};

struct PluginTaskSubscriptionSnapshot
{
    std::size_t liveTransfers = 0;
    /// 已产生有限结果元数据、等待正文 ACK 或节点确认的记录数量。
    std::size_t pendingConfirmations = 0;
    std::size_t rpcTails = 0;
    bool fetching = false;
    bool stopping = false;
};

/** @brief 插件主动领取本机任务；唯一线程串行领取及确认查询，不重放计算。
 * 领取响应丢失保留 fetchId 并查询同一个 offer，原等待尚未结束时不发起新领取。
 * 借用 Runtime 至运行及通信全部排空；每个槽覆盖输入/结果流与确认 RPC 的实际尾部。
 * 正文只由 TaskStream 与 Runtime 拥有，订阅记录仅保存绑定和结果元数据。
 */
class PluginTaskSubscription final
{
public:
    PluginTaskSubscription(
        PluginRuntime& runtime, std::shared_ptr<TaskStream> streams, PluginTaskSubscriptionOptions options
    );
    ~PluginTaskSubscription();
    PluginTaskSubscription(const PluginTaskSubscription&) = delete;
    PluginTaskSubscription& operator=(const PluginTaskSubscription&) = delete;
    bool Start();
    /** @brief 停止领取并取消正在等待的领取/输入握手；结果确认通道保留至真实尾部结束。 */
    void CloseFetch();
    /** @brief 在调用方首次停止期限内等待线程、流关闭通知和确认请求；禁止在本对象回调内等待。 */
    bool WaitDrained(std::chrono::milliseconds timeout);
    PluginTaskSubscriptionSnapshot Snapshot() const;

private:
    struct State;
    std::shared_ptr<State> m_state;
    std::thread m_thread;
};
}  // namespace plugin
}  // namespace dcp
#endif
