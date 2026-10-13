/** @file WorkflowContext.h
 * @brief 插件普通函数编排入口；调用期间的等待与执行容量由 Runtime 管理。
 */
#ifndef DCP_PLUGINS_FRAMEWORK_WORKFLOW_CONTEXT_H
#define DCP_PLUGINS_FRAMEWORK_WORKFLOW_CONTEXT_H

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "ExecutorOutcome.h"
#include "contracts/ExecutionContract.h"
#include "contracts/PluginContract.h"

namespace dcp::plugin {
/** @brief 装配层注入的异步调用；拥有输入，完成可内联且完成责任只交付一次。 */
using WorkflowCancellation = std::function<void()>;
using WorkflowInvokePort =
    std::function<WorkflowCancellation(execution_contract::ChildInvocation, execution_contract::ExecutionDone)>;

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
    std::optional<std::size_t> maxResultSize = std::nullopt;  ///< 每个子调用结果上限，单位字节；缺失沿用父预算。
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
struct CallSummary
{
    std::vector<CallItemSummary> items;
};

/** @brief 拥有型子调用正文；显式剩余期限从准备返回开始计时，单位毫秒。
 * 缺失期限保留旧调用默认值；期限为零拒绝调用。
 */
struct PreparedChildCall
{
    std::string inputData;
    std::optional<std::uint64_t> remainingTimeout = std::nullopt;
};

class WorkflowContext;
/** @brief 固定逻辑插件的调用入口；仅借用父上下文，不得越过 ExecuteWorkflow 返回。
 * 参数为业务自行编码的原始正文；平台从根接纳时冻结的发布选择操作和编码。
 */
class PluginCaller final
{
public:
    using InputPreparer = std::function<CallResult<std::string>(std::size_t)>;
    using PreparedInputPreparer = std::function<CallResult<PreparedChildCall>(std::size_t)>;
    using ResultConsumer =
        std::function<std::optional<CallFailure>(std::size_t, execution_contract::ExecutionOutcome&&)>;

    /** @brief 发起一个调用；等待让出父 activity，完整结果返回前恢复 activity。
     * maxResultSize 单位为字节；缺失时使用父预算，显式预算必须为正，仍由平台复核容量。
     */
    execution_contract::ExecutionOutcome Call(
        std::string_view operation, std::string parameters, std::optional<std::size_t> maxResultSize = std::nullopt
    ) const;
    /** @brief 发起拥有型调用，显式期限仍受父期限约束。 */
    execution_contract::ExecutionOutcome Call(
        std::string_view operation, PreparedChildCall parameters,
        std::optional<std::size_t> maxResultSize = std::nullopt
    ) const;
    /** @brief 有界小集合，结果保持输入顺序；所有参数所有权转移给运行时。 */
    std::vector<execution_contract::ExecutionOutcome> Call(
        std::string_view operation, std::vector<std::string> parameters, CallOptions options = {},
        std::optional<std::size_t> maxResultSize = std::nullopt
    ) const;
    /** @brief 惰性窗口；准备和消费串行运行于父 activity，通信回调不保存业务闭包。
     * consume 返回失败或抛异常时记录该项；StopPending 阻止随后派发。
     * 摘要只保留失败、真实回执或未派发状态，不保存第二份结果正文。
     */
    CallSummary Call(
        std::string_view operation, std::size_t count, InputPreparer prepare, ResultConsumer consume,
        CallOptions options = {4, CallFailurePolicy::kStopPending},
        std::optional<std::size_t> maxResultSize = std::nullopt
    ) const;

    /** @brief 惰性拥有型准备；窗口中其他准备和派发等待均计入显式剩余期限。 */
    CallSummary Call(
        std::string_view operation, std::size_t count, PreparedInputPreparer prepare, ResultConsumer consume,
        CallOptions options = {4, CallFailurePolicy::kStopPending}
    ) const;

private:
    friend class WorkflowContext;
    PluginCaller(const WorkflowContext& context, std::string pluginId);
    execution_contract::ExecutionCall MakeCall(
        std::string_view operation, std::string parameters, std::size_t maxResultSize
    ) const;
    execution_contract::ExecutionCall MakeCall(
        std::string_view operation, PreparedChildCall parameters, std::size_t maxResultSize
    ) const;
    std::size_t ResultBudget(std::optional<std::size_t> requested) const;
    const WorkflowContext& m_context;
    std::string m_pluginId;
};

/** @brief 仅借用当前工作流会话；不得跨线程共享或越过 ExecuteWorkflow 返回。
 * Call 等待期间让出 activity，普通结果（含子错误）恢复前重新获取。
 * 根停止/期限在受控等待边界终止工作流；不得吞掉 Runtime 内部终止信号，或持锁调用 Call。
 */
class WorkflowContext final
{
public:
    /** @brief Runtime 在父 activity 内消费已就绪结果；false 请求停止后续派发。 */
    using CallObserver = std::function<bool(std::size_t, execution_contract::ExecutionOutcome&)>;
    using CallPort = std::function<std::vector<execution_contract::ExecutionOutcome>(
        std::vector<execution_contract::ExecutionCall>, CallOptions, CallObserver
    )>;
    /** @brief Runtime装配值；缺失准备期限保留派发时的原默认行为，不持有本地时钟。 */
    struct PreparedInvocation
    {
        execution_contract::ExecutionCall invocation;
        std::optional<std::uint64_t> remainingTimeout = std::nullopt;
    };
    using InputPreparer = std::function<CallResult<PreparedInvocation>(std::size_t)>;
    using LazyCallPort =
        std::function<std::vector<CallItemSummary>(std::size_t, InputPreparer, CallOptions, CallObserver)>;
    /** @brief Runtime 装配入口，插件作者从 ExecuteWorkflow 参数取得上下文。 */
    WorkflowContext(
        CallPort call, std::function<bool()> stopRequested, std::function<void(WorkflowProgress)> progress,
        LazyCallPort lazyCall = {}, std::size_t maxResultSize = 64 * 1024 * 1024, std::string rootTaskId = {},
        std::string taskId = {}
    );
    WorkflowContext(const WorkflowContext&) = delete;
    WorkflowContext& operator=(const WorkflowContext&) = delete;
    WorkflowContext(WorkflowContext&&) = delete;
    WorkflowContext& operator=(WorkflowContext&&) = delete;

    /** @brief 获取逻辑插件调用入口；入口拥有插件 ID，借用当前上下文。 */
    PluginCaller ForPlugin(std::string_view pluginId) const;
    const std::string& RootTaskId() const noexcept { return m_rootTaskId; }
    const std::string& TaskId() const noexcept { return m_taskId; }
    bool StopRequested() const;
    /** @brief 本次调用已接纳的最终结果上限，业务分配/编码前据此预估。 */
    /** @brief 本工作流结果容量上限，单位字节。 */
    std::size_t MaxResultSize() const noexcept { return m_maxResultSize; }
    void ReportProgress(WorkflowProgress progress) const;

private:
    friend class PluginCaller;
    static CallFailure Failure(const execution_contract::ExecutionOutcome& outcome);
    std::vector<execution_contract::ExecutionOutcome> CallImpl(
        std::vector<execution_contract::ExecutionCall> invocations, CallOptions options, CallObserver observer
    ) const;
    std::string m_rootTaskId;
    std::string m_taskId;
    CallPort m_call;
    LazyCallPort m_lazyCall;
    std::function<bool()> m_stopRequested;
    std::function<void(WorkflowProgress)> m_progress;
    std::size_t m_maxResultSize;
};

/** @brief Workflow 与同步计算分别表达，装配层以操作定义选择执行器。 */
class PluginWorkflowExecutor
{
public:
    virtual ~PluginWorkflowExecutor() = default;
    virtual ExecutorOutcome ExecuteWorkflow(
        const execution_contract::ExecutionRequest& request, const WorkflowContext& context
    ) = 0;
};
}  // namespace dcp::plugin
#endif  // DCP_PLUGINS_FRAMEWORK_WORKFLOW_CONTEXT_H
