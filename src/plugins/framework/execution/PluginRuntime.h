/** @brief 插件实例的统一执行入口，管理业务结果及请求真实尾部。 */
#ifndef DCP_PLUGIN_EXECUTION_PLUGIN_RUNTIME_H
#define DCP_PLUGIN_EXECUTION_PLUGIN_RUNTIME_H

#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <string>

#include "ComputeRuntime.h"
#include "ExecutionTracker.h"
#include "RuntimeDrain.h"
#include "WorkflowRuntime.h"
#include "contracts/ExecutionContract.h"
#include "contracts/PluginContract.h"

namespace dcp::plugin {
struct PluginRuntimeOptions
{
    PluginDefinition descriptor;
    std::string instanceId;
    std::string instanceName;
    PluginCapabilities policy;
    execution_contract::TaskExecutionAuthorizer authorize;
    std::shared_ptr<ExecutionTracker> executions;
    std::shared_ptr<RuntimeAdmission> admission;
    std::shared_ptr<RuntimeActivity> activity;
    std::shared_ptr<PluginShutdown> shutdown;
    std::shared_ptr<storage::FileStore> files;
};

struct PluginRuntimeSnapshot
{
    ComputeRuntimeSnapshot compute{ComputeRuntimeState::kRunning, 0, 0, 0, 0, 0, 0, {}};
    WorkflowRuntimeSnapshot workflow;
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
        /** @brief 输入完整后移入执行机制；本记录只能提交一次，允许同步完成。 */
        void Execute(payload::Payload input, TaskDone done);
        /** @brief 本机确认后已保守缩短的绝对期限，不因正文到达而刷新。 */
        std::chrono::steady_clock::time_point Deadline() const noexcept;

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
        execution_contract::ExecutionAuthorization metadata, std::chrono::steady_clock::time_point deadline
    );
    /** @brief 接管运行机制；它们必须与 options 使用同一实例及共享账本。 */
    PluginRuntime(
        std::unique_ptr<ComputeRuntime> compute, std::unique_ptr<WorkflowRuntime> workflow, PluginRuntimeOptions options
    );
    /** @brief 独立 Compute 消费者入口，创建并共享本实例准入与计算账本。 */
    PluginRuntime(
        std::unique_ptr<PluginExecutor> executor, ComputeRuntimeOptions options, PluginDefinition descriptor,
        std::string instanceName, execution_contract::TaskExecutionAuthorizer authorize
    );
    ~PluginRuntime();
    PluginRuntime(const PluginRuntime&) = delete;
    PluginRuntime& operator=(const PluginRuntime&) = delete;

    /** @brief 值合同执行；拥有输入，完成允许内联且只交付一次，期限包含授权和输入读取。
     * 完成回调不能调用等待自身排空的 Stop/WaitStopped 或销毁运行时。
     */
    void Execute(
        std::string expectedInstanceId, execution_contract::BoundExecution invocation,
        std::chrono::steady_clock::time_point deadline, execution_contract::ExecutionDone done
    );
    /** @brief 本地载荷执行入口；绑定元数据须与输入编码和真实长度一致。
     * 结果直接交付调用方，不发布远端引用；完成与真实退出遵循 Execute 的相同合同。
     */
    void ExecuteTask(
        execution_contract::ExecutionAuthorization metadata, payload::Payload input,
        std::chrono::steady_clock::time_point deadline, TaskDone done
    );
    /** @brief RPC 原消息的独立预留，调用方持有到真实回复尾部。 */
    std::shared_ptr<RuntimeAdmissionLease> AcquireWireInput(std::size_t bytes);
    bool Cancel(const std::string& taskId, execution_contract::ExecutionCode reason);
    std::optional<execution_contract::ExecutionState> Find(const std::string& taskId) const;
    const PluginAdvertisement& Advertisement() const noexcept;
    const std::string& InstanceId() const noexcept;
    const std::string& InstanceName() const noexcept;
    PluginRuntimeSnapshot Snapshot() const;
    void RequestStop();
    bool WaitStopped();
    void Stop();

private:
    using Input = std::variant<execution_contract::ExecutionPayload, payload::Payload>;
    using Completion = std::variant<execution_contract::ExecutionDone, TaskDone>;
    void ExecuteInput(
        std::string expectedInstanceId, execution_contract::ExecutionAuthorization metadata, Input input,
        std::chrono::steady_clock::time_point deadline, Completion done
    );
    void PrepareRequest(
        const std::shared_ptr<Request>& request, const std::string& expectedInstanceId,
        execution_contract::ExecutionAuthorization metadata, std::chrono::steady_clock::time_point deadline
    );
    void DispatchInput(const std::shared_ptr<Request>& request, Input input);
    void ValidateMechanisms() const;
    std::unique_ptr<ComputeRuntime> m_compute;
    std::unique_ptr<WorkflowRuntime> m_workflow;
    PluginRuntimeOptions m_options;
    PluginAdvertisement m_advertisement;
    RuntimeDrain m_drain;
};
}  // namespace dcp::plugin
#endif
