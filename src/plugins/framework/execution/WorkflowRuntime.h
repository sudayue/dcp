/** @file WorkflowRuntime.h
 * @brief 插件 execution 内部的工作流机制，正式装配和共享状态由 PluginRuntime 负责。
 */
#ifndef DCP_PLUGINS_FRAMEWORK_EXECUTION_WORKFLOW_RUNTIME_H
#define DCP_PLUGINS_FRAMEWORK_EXECUTION_WORKFLOW_RUNTIME_H

#include <chrono>
#include <cstddef>
#include <functional>
#include <memory>
#include <vector>

#include "PluginExecutionLimits.h"
#include "PluginShutdown.h"
#include "RuntimeActivity.h"
#include "RuntimeAdmission.h"
#include "contracts/ExecutionCall.h"
#include "contracts/PluginRegistration.h"
#include "plugins/framework/api/WorkflowContext.h"
#include "transport/TaskExecution.h"

namespace dcp::plugin {

struct WorkflowRuntimeOptions
{
    /// 正文与结果由本机流交付；接收工厂先取得结果槽预算，完成可内联且只交付一次。
    std::function<
        WorkflowCancellation(dcp::TaskStreamChildRequest, payload::Payload, TaskPayloadReceiverFactory, TaskDone)>
        invokeTask;
    std::shared_ptr<storage::FileStore> files;
    std::shared_ptr<RuntimeAdmission> admission;
    /// 单次集合输入上限，单位字节；仍须在共享 admission 中取得实际预留。
    std::size_t maxCallInputSize = 64 * 1024 * 1024;
    /// 当前仍保留完整正文的结果总长度上限，单位字节；文件结果也按完整长度计费。
    std::size_t maxBatchResultSize = 256 * 1024 * 1024;
    std::size_t maxBatchCalls = 1024;
    std::size_t maxCallWindow = 4;
    std::chrono::milliseconds shutdownTimeout{5000};
    std::shared_ptr<PluginShutdown> shutdown = std::make_shared<PluginShutdown>();
    std::function<void(const std::string&, WorkflowProgress)> progress;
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
        std::shared_ptr<PluginWorkflowExecutor> executor, std::shared_ptr<RuntimeActivity> activity,
        WorkflowRuntimeOptions options
    );
    ~WorkflowRuntime();
    WorkflowRuntime(const WorkflowRuntime&) = delete;
    WorkflowRuntime& operator=(const WorkflowRuntime&) = delete;

    /** @brief 接纳完整操作及拥有型输入，在 bthread 执行；文件在取得父 activity 后读取。
     * 完成回调在锁外，实际退出和回调尾部结束后释放会话；输入副本单独取得额度。
     */
    void CalculateAsync(PluginExecutionTask request, PluginExecutionBudget budget, ExecutorDone done);
    void RequestStop();
    /** @brief 只在 RequestStop 后等待本运行时会话与非空输入预留排空；超时返回 false。
     * 零字节调用捕获及完整 RPC 尾部由调用端口的拥有者独立排空，不能由字节数推断其已退出。
     * 不得从当前工作流或它的完成回调中等待自身。
     */
    bool WaitStopped();
    WorkflowRuntimeSnapshot Snapshot() const;

private:
    struct Impl;
    std::shared_ptr<Impl> m_impl;
};

}  // namespace dcp::plugin
#endif  // DCP_PLUGINS_FRAMEWORK_EXECUTION_WORKFLOW_RUNTIME_H
