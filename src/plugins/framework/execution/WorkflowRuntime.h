/** @file WorkflowRuntime.h
 * @brief 保留普通函数栈的有界工作流会话，与 Compute 共用 activity。
 */
#ifndef DCP_PLUGINS_FRAMEWORK_EXECUTION_WORKFLOW_RUNTIME_H
#define DCP_PLUGINS_FRAMEWORK_EXECUTION_WORKFLOW_RUNTIME_H

#include <chrono>
#include <cstddef>
#include <memory>

#include "PluginExecutionLimits.h"
#include "PluginShutdown.h"
#include "RuntimeActivity.h"
#include "RuntimeAdmission.h"
#include "plugins/framework/WorkflowContext.h"
#include "transport/TaskExecution.h"

namespace dcp::plugin {

struct WorkflowRuntimeOptions
{
    /// 正文与结果由本机流交付，接收工厂先取得结果槽预算；正式宿主优先使用此端口。
    std::function<WorkflowCancellation(
        execution_contract::ChildCallMetadata, payload::Payload, std::chrono::steady_clock::time_point,
        TaskPayloadReceiverFactory, TaskDone
    )>
        invokeTask;
    std::shared_ptr<storage::FileStore> files;
    std::size_t maxLiveSessions = 64;
    std::shared_ptr<RuntimeAdmission> admission;
    std::size_t maxInputSize = 16 * 1024 * 1024;  ///< 单次根输入容量上限，单位字节。
    /// 全部根请求及集合调用仍持有的输入总额，单位字节，包括尚未结束的调用捕获。
    std::size_t maxRetainedInputSize = 64 * 1024 * 1024;
    /// 单次集合输入上限，单位字节；仍须在 maxRetainedInputSize 中取得实际预留。
    std::size_t maxCallInputSize = 64 * 1024 * 1024;
    std::size_t maxResultSize = 256 * 1024 * 1024;  ///< 单次结果容量上限，单位字节。
    /// 当前尚未消费的结果真实长度上限，单位字节；文件结果也按完整长度计费。
    std::size_t maxBatchResultSize = 256 * 1024 * 1024;
    std::size_t maxBatchCalls = 1024;
    std::size_t maxCallWindow = 4;
    std::chrono::milliseconds shutdownTimeout{5000};
    std::shared_ptr<PluginShutdown> shutdown = std::make_shared<PluginShutdown>();
    std::function<void(const std::string&, WorkflowProgress)> progress;
    /// 完成通道只做有界数据直取/校验，回调拥有运行状态；业务codec仍在父activity串行执行。
    std::function<execution_contract::ExecutionOutcome(
        execution_contract::ExecutionOutcome, const std::string&, std::chrono::steady_clock::time_point
    )>
        materializeResult;
};

struct WorkflowRuntimeSnapshot
{
    std::size_t liveSessions = 0;
    std::size_t inputSize = 0;  ///< 当前仍持有的输入总容量，单位字节。
    std::size_t waiting = 0;
    std::size_t resumeQueued = 0;
    bool stopping = false;
};

class WorkflowRuntime final
{
public:
    using Outcome = ExecutorOutcome;

    /** @brief app 在注册前注入调用端口；activity 与同步 Compute Runtime 共享。 */
    WorkflowRuntime(
        std::unique_ptr<PluginWorkflowExecutor> executor, WorkflowInvokePort invoke,
        std::shared_ptr<RuntimeActivity> activity, WorkflowRuntimeOptions options = {}
    );
    ~WorkflowRuntime();
    WorkflowRuntime(const WorkflowRuntime&) = delete;
    WorkflowRuntime& operator=(const WorkflowRuntime&) = delete;

    /** @brief 接纳后在 bthread 执行；回调在锁外，实际退出与回调尾部排空后释放会话。 */
    void CalculateAsync(execution_contract::ExecutionRequest request, PluginExecutionBudget budget, ExecutorDone done);
    /** @brief 拥有本地输入；文件只在取得父 activity 后读取，内存副本另外计费。 */
    void CalculateTaskAsync(TaskRequest request, PluginExecutionBudget budget, ExecutorDone done);
    void RequestStop();
    /** @brief 只在 RequestStop 后等待本运行时会话与非空输入预留排空；超时返回 false。
     * 零字节调用捕获及完整 RPC 尾部由调用端口的拥有者独立排空，不能由字节数推断其已退出。
     * 不得从当前工作流或它的完成回调中等待自身。
     */
    bool WaitStopped();
    WorkflowRuntimeSnapshot Snapshot() const;
    /** @brief 核对同一实例共享状态及本机制实际支持的 Workflow 广告容量；装配期间不运行业务。 */
    bool SharesState(const RuntimeAdmission& admission, const RuntimeActivity& activity, const PluginShutdown& shutdown)
        const noexcept;
    bool Supports(const PluginDefinition& definition, const PluginCapabilities& capabilities) const;

private:
    struct Impl;
    std::shared_ptr<Impl> m_impl;
};

}  // namespace dcp::plugin
#endif  // DCP_PLUGINS_FRAMEWORK_EXECUTION_WORKFLOW_RUNTIME_H
