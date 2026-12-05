#ifndef DCP_PLUGINS_FRAMEWORK_EXECUTION_CHILD_CALL_SESSION_H
#define DCP_PLUGINS_FRAMEWORK_EXECUTION_CHILD_CALL_SESSION_H

#include <functional>
#include <memory>

#include "PluginExecutionLimits.h"
#include "PluginInstanceConfiguration.h"
#include "PluginShutdown.h"
#include "RuntimeActivity.h"
#include "RuntimeAdmission.h"
#include "RuntimeDrain.h"
#include "plugins/framework/api/PluginContextPorts.h"
#include "transport/TaskExecution.h"

namespace dcp::plugin {
struct PluginContextPorts;

/** @brief 运行时持有的子调用取消动作。 */
using WorkflowCancellation = std::function<void()>;

/** @brief 受控等待边界的终止信号；只由统一运行时捕获，避免业务误吞取消。 */
struct ExecutionInterrupted
{
    execution_contract::ExecutionCode code;
    bool executionMayContinue;
};

struct ChildCallOptions
{
    std::function<WorkflowCancellation(TaskStreamChildRequest, payload::Payload, TaskPayloadReceiverFactory, TaskDone)>
        invokeTask;
    std::shared_ptr<storage::FileStore> files;
    std::shared_ptr<const PluginRuntimeConfiguration> configuration;
    std::shared_ptr<RuntimeAdmission> admission;
    std::shared_ptr<PluginShutdown> shutdown;
    std::shared_ptr<RuntimeActivity> cleanup;
    std::function<std::shared_ptr<RuntimeDrain::Lease>()> retainTail;
    std::size_t maxBatchResultSize = 256 * 1024 * 1024;
    std::size_t maxBatchCalls = 1024;
    std::function<void(const std::string&, WorkflowProgress)> progress;
};

/** @brief 统一执行会话在子调用等待边界归还、恢复其活动许可。 */
struct ChildCallHooks
{
    std::function<void()> suspend;
    std::function<bool()> resume;
    std::shared_ptr<RuntimeActivity::Lease> cleanup;
};

/** @brief 当前执行栈的子调用状态；不拥有执行线程、排队或另一套业务入口。 */
class ChildCallSession final
{
public:
    ChildCallSession(
        const PluginExecutionTask& request, PluginExecutionBudget budget,
        std::shared_ptr<const ChildCallOptions> options, ChildCallHooks hooks
    );
    ~ChildCallSession();
    ChildCallSession(const ChildCallSession&) = delete;
    ChildCallSession& operator=(const ChildCallSession&) = delete;
    /** @brief 生成当前会话的借用端口；调用者在 Execute 栈内保活端口和当前会话。 */
    PluginContextPorts MakePorts(std::function<bool()> stopRequested);
    /** @brief 通过统一的有界执行调度惰性子调用。 */
    CallSummary CallLazy(
        std::size_t count, PluginContextPorts::InputPreparer prepare, CallOptions options,
        PluginContextPorts::CallConsumer consume
    );
    /** @brief 校验并投递当前执行的进度。 */
    void ReportProgress(WorkflowProgress progress);
    bool ExecutionMayContinue() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};
}  // namespace dcp::plugin
#endif
