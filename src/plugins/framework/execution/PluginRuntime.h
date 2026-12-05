/** @brief 插件实例的统一执行入口，管理业务结果及请求真实尾部。 */
#ifndef DCP_PLUGIN_EXECUTION_PLUGIN_RUNTIME_H
#define DCP_PLUGIN_EXECUTION_PLUGIN_RUNTIME_H

#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <variant>

#include "ExecutionRuntime.h"
#include "ExecutionTracker.h"
#include "PluginInstanceConfiguration.h"
#include "RuntimeDrain.h"
#include "contracts/ExecutionCall.h"
#include "contracts/ExecutionOutcome.h"
#include "contracts/ExecutionState.h"
#include "plugins/framework/api/Plugin.h"

namespace dcp::plugin {
struct PluginRuntimeOptions
{
    PluginInstanceConfiguration configuration;
    std::shared_ptr<const HostedExecution> hostedExecution;
    /** @brief 完整输入接管后领取一次执行权；空值为成功，非空为明确失败。
     * deadline 只能缩短原绝对期限；响应丢失只查询同一任务的原授权，不重新领取或重执行。
     * 恢复原授权成功也不刷新期限。回调在运行时锁外执行，不得等待本任务自身排空。
     */
    std::function<std::optional<
        execution_contract::
            ExecutionOutcome>(const execution_contract::ExecutionReference&, std::chrono::steady_clock::time_point&)>
        authorize;
    /// 出站子调用和退出报告端口；捕获须覆盖运行时及报告真实尾部。
    decltype(ChildCallOptions::invokeTask) invokeTask;
    std::function<bool(execution_contract::ExecutionState, const std::string&)> reportExit;
    std::shared_ptr<PluginShutdown> shutdown;
    std::shared_ptr<storage::FileStore> files;
};

struct PluginRuntimeSnapshot
{
    ExecutionRuntimeSnapshot execution{ExecutionRuntimeState::kRunning, 0, 0, 0, 0, 0, 0, {}};
    RuntimeAdmissionSnapshot admission;
    ExecutionTrackerSnapshot executions;
    storage::FileStoreSnapshot payload;
    std::size_t activity = 0;
    bool stopping = false;
};

class PluginRuntime final
{
    struct Request;

public:
    /** @brief 接收前已确认的任务记录；拥有逻辑名额、输入额度和准确执行退出租约。 */
    class Task final
    {
    public:
        /** @brief 输入完整后移入执行机制；本记录只能提交一次，允许同步完成。
         * 完成回调不能等待自身排空的 Stop/WaitStopped 或销毁运行时。
         */
        void Execute(payload::Payload input, TaskDone done);
        /** @brief 正文接收期间使用的原绝对期限，不因正文到达而刷新；执行授权只能进一步缩短。
         * 在提交 Execute 前读取，不能与执行提交并发访问本记录。
         */
        std::chrono::steady_clock::time_point Deadline() const noexcept;
        /** @brief 正文接收前读取已接纳的完整流合同；不得与 Execute 并发访问。 */
        TaskStreamContract Contract() const;
        TaskPayloadReceiverFactory InputReceiver() const;

    private:
        friend class PluginRuntime;
        Task(PluginRuntime& owner, std::shared_ptr<Request> request);
        PluginRuntime& m_owner;
        std::shared_ptr<Request> m_request;
    };
    /** @brief 合同校验与资源预留先于正文接收，完整输入之后取得一次执行授权。
     * 失败不留下待执行任务，成功记录须覆盖接收尾部。
     * 未提交即释放的记录报告未派发并归还资源；不自动恢复或重执行。
     */
    std::variant<std::shared_ptr<Task>, TaskOutcome> PrepareTask(
        execution_contract::ExecutionAssignment metadata, std::size_t inputSize,
        std::chrono::steady_clock::time_point deadline
    );
    /** @brief 共享拥有插件实体并建立实例唯一的准入和退出账本，装配统一执行机制。
     * options 的有效配置及实例身份已在宿主装配入口接纳；业务活动由本代唯一门禁与 FIFO 调度管理。
     */
    PluginRuntime(std::shared_ptr<Plugin> plugin, PluginRuntimeOptions options);
    ~PluginRuntime();
    PluginRuntime(const PluginRuntime&) = delete;
    PluginRuntime& operator=(const PluginRuntime&) = delete;

    bool Cancel(const std::string& taskId, execution_contract::ExecutionCode reason);
    std::optional<execution_contract::ExecutionState> Find(const std::string& taskId) const;
    const PluginInstanceConfiguration& Configuration() const noexcept;
    PluginAdvertisement Advertisement() const;
    const std::string& InstanceId() const noexcept;
    const std::string& InstanceName() const noexcept;
    PluginRuntimeSnapshot Snapshot() const;
    /** @brief 关闭共享准入并请求统一执行机制停止；不等待执行和通信借用退出。 */
    void RequestStop();
    /** @brief 停止请求后按首次绝对期限等待机制、请求捕获及退出事实被上游接管。
     * true 确认本入口的实际尾部排空；false 不授予释放借用依赖或重启的许可。
     * 独立流、子调用通信和作者后台资源仍由宿主按依赖顺序排空；不得从自身完成回调等待。
     */
    bool WaitStopped();
    /** @brief 请求停止并作有界等待；返回不提供排空证明，需确认时检查 WaitStopped 的结果。 */
    void Stop();

private:
    std::optional<ExecutorOutcome> PrepareRequest(
        const std::shared_ptr<Request>& request, execution_contract::ExecutionAssignment metadata,
        std::size_t inputSize, std::chrono::steady_clock::time_point deadline
    );
    void DispatchInput(const std::shared_ptr<Request>& request, payload::Payload input);
    std::shared_ptr<Plugin> m_plugin;
    std::shared_ptr<const PluginInstanceConfiguration> m_configuration;
    decltype(PluginRuntimeOptions::authorize) m_authorize;
    std::shared_ptr<PluginShutdown> m_shutdown;
    std::shared_ptr<const HostedExecution> m_hostedExecution;
    std::shared_ptr<storage::FileStore> m_files;
    std::shared_ptr<RuntimeAdmission> m_admission;
    std::shared_ptr<ExecutionTracker> m_executions;
    std::unique_ptr<ExecutionRuntime> m_execution;
    RuntimeDrain m_drain;
    std::mutex m_stopMutex;
};
}  // namespace dcp::plugin
#endif
