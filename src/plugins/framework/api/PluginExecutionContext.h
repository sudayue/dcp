/** @file PluginExecutionContext.h
 * @brief 插件统一执行上下文；调用期间的等待与执行容量由 Runtime 管理。
 */
#ifndef DCP_PLUGINS_FRAMEWORK_API_PLUGIN_EXECUTION_CONTEXT_H
#define DCP_PLUGINS_FRAMEWORK_API_PLUGIN_EXECUTION_CONTEXT_H

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "ExecutorOutcome.h"
#include "contracts/ExecutionCall.h"
#include "contracts/ExecutionOutcome.h"
#include "contracts/PluginContract.h"

namespace dcp::plugin {
/** @brief 运行时持有的子调用取消动作。 */
using WorkflowCancellation = std::function<void()>;

/** @brief 有限进度快照；total=0 表示当前阶段总量未知。 */
struct WorkflowProgress
{
    std::string stage;
    std::size_t completed = 0;
    std::size_t total = 0;
};
enum class CallFailurePolicy
{
    kCollectAll,
    kStopPending,
};
struct CallOptions
{
    std::size_t maxInFlight = 4;
    CallFailurePolicy failurePolicy = CallFailurePolicy::kCollectAll;
};
struct CallFailure
{
    execution_contract::ExecutionCode code;
    std::string message;
    std::string diagnostics;
    std::optional<int> externalCode = std::nullopt;
    bool executionMayContinue = false;
};
template <typename TValue>
using CallResult = std::variant<TValue, CallFailure>;
struct CallNotDispatched
{
};
using CallItemSummary = std::variant<execution_contract::ExecutionReceipt, CallFailure, CallNotDispatched>;
using CallSummary = std::vector<CallItemSummary>;

/** @brief 当前执行拥有的待选择子请求；关联和父任务绑定由 Runtime 派发时建立。 */
struct WorkflowCall
{
    PluginOperationRef target;
    std::string inputData;
};

class PluginExecutionContext;
/** @brief 固定逻辑插件的调用入口；仅借用父上下文，不得越过 Execute 返回。
 * 参数为业务自行编码的原始正文；平台从根接纳时冻结的发布选择操作和编码。
 */
class PluginCaller final
{
public:
    using InputPreparer = std::function<CallResult<std::string>(std::size_t)>;
    using ResultConsumer =
        std::function<std::optional<CallFailure>(std::size_t, execution_contract::ExecutionOutcome&&)>;

    /** @brief 发起一次原始字节调用，继承父期限，结果受目标操作固定上限约束。 */
    execution_contract::ExecutionOutcome Call(std::string_view operation, std::string parameters) const;
    /** @brief 有界小集合，结果保持输入顺序；所有参数所有权转移给运行时。 */
    std::vector<execution_contract::ExecutionOutcome> Call(
        std::string_view operation, std::vector<std::string> parameters, CallOptions options = {}
    ) const;
    /** @brief 惰性窗口；准备和消费串行运行于父 activity，通信回调不保存业务闭包。
     * consume 返回失败或抛异常时记录该项；StopPending 阻止随后派发。
     * 消费者可以只读或移动结果；返回后运行时销毁剩余正文，再归还窗口结果额度。
     * 摘要只保留失败、真实回执或未派发状态；消费者自行移走的正文由消费者管理。
     */
    CallSummary Call(
        std::string_view operation, std::size_t count, InputPreparer prepare, ResultConsumer consume,
        CallOptions options = {4, CallFailurePolicy::kStopPending}
    ) const;

private:
    friend class PluginExecutionContext;
    PluginCaller(const PluginExecutionContext& context, std::string pluginId);
    WorkflowCall MakeCall(std::string_view operation, std::string parameters) const;
    const PluginExecutionContext& m_context;
    std::string m_pluginId;
};

/** @brief 仅借用当前执行会话；不得跨线程共享或越过 Execute 返回。
 * Call 等待期间让出 activity，普通结果（含子错误）恢复前重新获取。
 * 根停止/期限在受控等待边界终止当前执行；不得吞掉 Runtime 内部终止信号，或持锁调用 Call。
 */
class PluginExecutionContext final
{
public:
    /** @brief 作者可见的根/当前任务身份，不携带节点地址或执行授权。 */
    struct TaskIdentity
    {
        std::string rootTaskId;
        std::string taskId;
    };
    /** @brief Runtime 在父 activity 内消费已就绪结果；false 请求停止后续派发。 */
    using CallObserver = std::function<bool(std::size_t, execution_contract::ExecutionOutcome&)>;
    using CallPort = std::function<
        std::vector<execution_contract::ExecutionOutcome>(std::vector<WorkflowCall>, CallOptions, CallObserver)>;
    using InputPreparer = std::function<CallResult<WorkflowCall>(std::size_t)>;
    using LazyCallPort =
        std::function<std::vector<CallItemSummary>(std::size_t, InputPreparer, CallOptions, CallObserver)>;
    /** @brief Runtime 装配入口，插件作者从 Execute 参数取得上下文。 */
    PluginExecutionContext() = default;
    PluginExecutionContext(
        CallPort call, std::function<bool()> stopRequested, std::function<void(WorkflowProgress)> progress,
        LazyCallPort lazyCall = {}, TaskIdentity identity = {}
    );
    PluginExecutionContext(const PluginExecutionContext&) = delete;
    PluginExecutionContext& operator=(const PluginExecutionContext&) = delete;
    PluginExecutionContext(PluginExecutionContext&&) = delete;
    PluginExecutionContext& operator=(PluginExecutionContext&&) = delete;

    std::string taskId;
    std::string rootTaskId;
    std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::time_point::max();
    std::size_t allowedThreads = 1;
    std::size_t maxResultSize = std::numeric_limits<std::size_t>::max();
    std::function<bool()> stopRequested;

    /** @brief 获取逻辑插件调用入口；入口拥有插件 ID，借用当前上下文。 */
    PluginCaller ForPlugin(std::string_view pluginId) const;
    /** @brief 将已有失败结果转换为作者可见摘要；调用方须先确认结果失败。 */
    static CallFailure SummarizeFailure(const execution_contract::ExecutionOutcome& outcome);
    const std::string& RootTaskId() const noexcept { return rootTaskId; }
    const std::string& TaskId() const noexcept { return taskId; }
    bool StopRequested() const;
    /** @brief 接纳作者进度；无观察回调时仍检查值，非法值先于宿主停止检查抛出 invalid_argument。 */
    void ReportProgress(WorkflowProgress progress) const;
    /** @brief 已销毁对应工作缓冲后缩减本次工作及候选结果预留，不包含独立原始输入租约。
     * 仅在 Execute 当前线程调用；bytes 不得大于当前预留，失败保持原值；未装配预算时直接成功。
     * 调用方仍须覆盖全部存活工作和后续候选结果分配，不能用本接口申请更多内存。
     */
    bool ReduceWorkingMemoryTo(std::size_t bytes) const;

private:
    friend class PluginCaller;
    friend class ExecutionRuntime;
    std::vector<execution_contract::ExecutionOutcome> CallImpl(
        std::vector<WorkflowCall> invocations, CallOptions options, CallObserver observer
    ) const;
    CallPort m_call;
    LazyCallPort m_lazyCall;
    std::function<void(WorkflowProgress)> m_progress;
    std::function<bool(std::size_t)> m_reduceWorkingMemory;
};

}  // namespace dcp::plugin
#endif  // DCP_PLUGINS_FRAMEWORK_API_PLUGIN_EXECUTION_CONTEXT_H
