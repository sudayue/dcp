/** @brief 插件任务的正向接收、结果确认及真实通信尾部。 */
#ifndef DCP_PLUGINS_FRAMEWORK_EXECUTION_PLUGIN_TASK_DELIVERY_H
#define DCP_PLUGINS_FRAMEWORK_EXECUTION_PLUGIN_TASK_DELIVERY_H

#include <chrono>
#include <cstddef>
#include <memory>
#include <string>
#include <thread>

namespace brpc {
class Controller;
}
namespace dcp {
class TaskStream;
namespace task::v12 {
class TaskAssignment;
class BoundTaskResponse;
}  // namespace task::v12
namespace plugin {
class PluginRuntime;
class PluginShutdown;

struct PluginTaskDeliveryOptions
{
    std::string platformEndpoint;
    std::string instanceId;
    std::size_t maxLiveSessions = 64;
    std::chrono::milliseconds retryBackoff{100};
    std::chrono::milliseconds rpcTimeout{3000};
    std::shared_ptr<PluginShutdown> shutdown;
};

struct PluginTaskDeliverySnapshot
{
    std::size_t liveTransfers = 0;
    /// 已产生有限结果元数据、等待正文 ACK 或节点确认的记录数量。
    std::size_t pendingConfirmations = 0;
    std::size_t rpcTails = 0;
    bool stopping = false;
};

/** @brief 接纳执行节点直接交付的任务；唯一线程只恢复结果确认，不重放计算。
 * 借用 Runtime 至运行和通信全部排空；每个槽覆盖输入/结果流与确认 RPC 的实际尾部。
 * 正文由 TaskStream 与 Runtime 拥有，本对象仅保存确认所需绑定和有限结果元数据。
 */
class PluginTaskDelivery final
{
public:
    PluginTaskDelivery(PluginRuntime& runtime, std::shared_ptr<TaskStream> streams, PluginTaskDeliveryOptions options);
    ~PluginTaskDelivery();
    PluginTaskDelivery(const PluginTaskDelivery&) = delete;
    PluginTaskDelivery& operator=(const PluginTaskDelivery&) = delete;
    /** @brief 启动唯一结果确认线程；成功仅表示可接纳任务，不表示已向 Platform 登记就绪。
     * 重复启动、已关闭接纳或线程创建失败返回 false；本对象不支持停止后重启。
     */
    bool Start();
    /** @brief 校验派发合同并建立正文接收端；返回后由调用方完成当前 RPC 握手。
     * 失败在接收正文前明确拒绝；输入完整后才由 Runtime 申请一次执行权。
     * 不保存 Controller 或 response 的指针，角色捕获覆盖实际通信尾部。
     */
    void ExecuteTask(
        brpc::Controller& controller, const task::v12::TaskAssignment& request, task::v12::BoundTaskResponse& response
    );
    /** @brief 停止接纳新任务；既有结果确认继续运行至实际尾部结束。 */
    void CloseAdmission();
    /** @brief 在调用方首次停止期限内等待流关闭通知及确认线程；禁止在自身回调内等待。 */
    bool WaitDrained(std::chrono::milliseconds timeout);
    PluginTaskDeliverySnapshot Snapshot() const;

private:
    struct State;
    std::shared_ptr<State> m_state;
    std::thread m_thread;
};
}  // namespace plugin
}  // namespace dcp
#endif
