/** @brief 插件实例的统一执行入口，管理业务结果及请求真实尾部。 */
#ifndef DCP_PLUGIN_EXECUTION_PLUGIN_RUNTIME_H
#define DCP_PLUGIN_EXECUTION_PLUGIN_RUNTIME_H

#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <variant>

#include "ComputeRuntime.h"
#include "ExecutionTracker.h"
#include "RuntimeDrain.h"
#include "WorkflowRuntime.h"
#include "contracts/ExecutionCall.h"
#include "contracts/ExecutionOutcome.h"
#include "contracts/ExecutionState.h"
#include "contracts/PluginContract.h"

namespace dcp::plugin {
struct PluginRuntimeOptions
{
    PluginDefinition descriptor;
    std::string instanceId;
    std::string instanceName;
    PluginCapabilities policy;
    std::function<std::optional<
        execution_contract::
            ExecutionOutcome>(const execution_contract::ExecutionReference&, std::chrono::steady_clock::time_point&)>
        authorize;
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
        /** @brief 输入完整后移入执行机制；本记录只能提交一次，允许同步完成。
         * 完成回调不能等待自身排空的 Stop/WaitStopped 或销毁运行时。
         */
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
        execution_contract::ExecutionAssignment metadata, std::size_t inputSize,
        std::chrono::steady_clock::time_point deadline
    );
    /** @brief 接管运行机制；它们必须与 options 使用同一实例及共享账本。 */
    PluginRuntime(
        std::unique_ptr<ComputeRuntime> compute, std::unique_ptr<WorkflowRuntime> workflow, PluginRuntimeOptions options
    );
    ~PluginRuntime();
    PluginRuntime(const PluginRuntime&) = delete;
    PluginRuntime& operator=(const PluginRuntime&) = delete;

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
    void PrepareRequest(
        const std::shared_ptr<Request>& request, execution_contract::ExecutionAssignment metadata,
        std::size_t inputSize, std::chrono::steady_clock::time_point deadline
    );
    void DispatchInput(const std::shared_ptr<Request>& request, payload::Payload input);
    void ValidateMechanisms() const;
    std::unique_ptr<ComputeRuntime> m_compute;
    std::unique_ptr<WorkflowRuntime> m_workflow;
    PluginRuntimeOptions m_options;
    PluginAdvertisement m_advertisement;
    RuntimeDrain m_drain;
};
}  // namespace dcp::plugin
#endif
