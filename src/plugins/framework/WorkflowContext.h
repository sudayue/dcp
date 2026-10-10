/** @file WorkflowContext.h
 * @brief 插件普通函数编排入口；调用期间的等待与执行容量由 Runtime 管理。
 */
#ifndef DCP_PLUGINS_FRAMEWORK_WORKFLOW_CONTEXT_H
#define DCP_PLUGINS_FRAMEWORK_WORKFLOW_CONTEXT_H

#include <exception>
#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "ExecutorOutcome.h"
#include "contracts/ExecutionContract.h"

namespace dcp::plugin {
using dcp::execution_contract::ExecutionSuccess;

/** @brief 装配层注入的异步单次调用；拥有输入，完成可内联，完成责任只能交付一次。
 * 返回的可选取消函数仅请求子调用结束，不能声称远端算法已经退出。
 */
using WorkflowCancellation = std::function<void()>;
using WorkflowInvokePort =
    std::function<WorkflowCancellation(execution_contract::ChildInvocation, execution_contract::ExecutionDone)>;

/** @brief 有限进度快照，不携带业务载荷；total=0 表示当前阶段总量未知。 */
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

/** @brief 成功子调用的拥有业务结果和平台验证的实际回执。 */
template <typename TValue>
struct CompletedCall
{
    TValue value;
    execution_contract::ExecutionReceipt receipt;
};

struct CallNotDispatched
{
};
using CallItemSummary = std::variant<execution_contract::ExecutionReceipt, CallFailure, CallNotDispatched>;
struct CallSummary
{
    std::vector<CallItemSummary> items;
};

/** @brief 业务适配层定义的精确操作与 codec；平台运行时只处理拥有载荷。
 * codec 必须交付拥有的输入与结果值，不能返回指向临时载荷的 view 或借用引用。
 */
template <typename TInput, typename TOutput>
struct OperationRef
{
    dcp::PluginRelease target;
    std::string operation;
    std::function<CallResult<execution_contract::ExecutionPayload>(TInput)> encode;
    std::function<CallResult<TOutput>(execution_contract::ExecutionPayload)> decode;
    std::size_t maxResultBytes = 64 * 1024 * 1024;
};

/** @brief 仅借用当前工作流会话；不得跨线程共享或越过 ExecuteWorkflow 返回。
 * Call 等待期间让出 activity，普通结果（含子错误）恢复前重新获取。
 * 根停止/期限在受控等待边界终止工作流；业务不得吞掉 Runtime 的内部终止信号。
 * 不得持有业务锁调用 Call，也不得依赖跨等待保持 OS 线程局部状态。
 */
class WorkflowContext final
{
public:
    /** @brief Runtime 在父 activity 内消费已就绪结果；false 请求 StopPending 停止新派发。 */
    using CallObserver = std::function<bool(std::size_t, execution_contract::ExecutionOutcome&)>;
    using CallPort = std::function<std::vector<execution_contract::ExecutionOutcome>(
        std::vector<execution_contract::ExecutionCall>, CallOptions, CallObserver
    )>;
    using InputPreparer = std::function<CallResult<execution_contract::ExecutionCall>(std::size_t)>;
    using LazyCallPort =
        std::function<std::vector<CallItemSummary>(std::size_t, InputPreparer, CallOptions, CallObserver)>;

    /** @brief Runtime 装配入口，插件作者从 ExecuteWorkflow 参数取得上下文。 */
    WorkflowContext(
        CallPort call, std::function<bool()> stopRequested, std::function<void(WorkflowProgress)> progress,
        LazyCallPort lazyCall = {}, std::size_t maxResultBytes = 64 * 1024 * 1024, std::string rootTaskId = {},
        std::string taskId = {}
    );
    WorkflowContext(const WorkflowContext&) = delete;
    WorkflowContext& operator=(const WorkflowContext&) = delete;
    WorkflowContext(WorkflowContext&&) = delete;
    WorkflowContext& operator=(WorkflowContext&&) = delete;

    /** @brief 发起一次精确发布调用；输入所有权转移，期限不得长于父调用剩余期限。 */
    execution_contract::ExecutionOutcome Call(execution_contract::ExecutionCall invocation) const;
    /** @brief 类型化单次调用；编解码在父 workflow 的 activity 内执行。 */
    template <typename TInput, typename TOutput>
    CallResult<TOutput> Call(const OperationRef<TInput, TOutput>& operation, TInput input) const
    {
        if (!operation.encode || !operation.decode) {
            return CallFailure{execution_contract::ExecutionCode::kInvalidArgument, "操作 codec 不完整", {}};
        }
        auto encoded = operation.encode(std::move(input));
        if (auto* error = std::get_if<CallFailure>(&encoded)) {
            return std::move(*error);
        }
        execution_contract::ExecutionCall invocation;
        invocation.target = operation.target;
        invocation.request.operation = operation.operation;
        invocation.request.input = std::get<execution_contract::ExecutionPayload>(std::move(encoded));
        invocation.maxResultBytes = operation.maxResultBytes;
        auto outcome = Call(std::move(invocation));
        if (!outcome.IsSucceeded()) {
            return Failure(outcome);
        }
        return operation.decode(std::move(outcome).TakeResult());
    }
    /** @brief 类型化集合仍复用单次 InvokeAsync；编解码在父 activity 内串行，返回保持索引。
     * 完整输入列表用于有界小集合；大型集合使用准备/消费重载。
     */
    template <typename TInput, typename TOutput>
    std::vector<CallResult<TOutput>> Call(
        const OperationRef<TInput, TOutput>& operation, std::vector<TInput> inputs, CallOptions options = {}
    ) const
    {
        std::vector<std::optional<CallResult<TOutput>>> decoded(inputs.size());
        std::vector<execution_contract::ExecutionCall> invocations;
        std::vector<std::size_t> indices;
        bool encodingFailed = false;
        for (std::size_t index = 0; index < inputs.size(); ++index) {
            if (!operation.encode || !operation.decode) {
                decoded[index] =
                    CallFailure{execution_contract::ExecutionCode::kInvalidArgument, "操作 codec 不完整", {}};
                encodingFailed = true;
                continue;
            }
            if (encodingFailed && options.failurePolicy == CallFailurePolicy::kStopPending) {
                continue;
            }
            try {
                auto encoded = operation.encode(std::move(inputs[index]));
                if (auto* failure = std::get_if<CallFailure>(&encoded)) {
                    decoded[index] = std::move(*failure);
                    encodingFailed = true;
                    continue;
                }
                execution_contract::ExecutionCall invocation;
                invocation.target = operation.target;
                invocation.request.operation = operation.operation;
                invocation.request.input = std::get<execution_contract::ExecutionPayload>(std::move(encoded));
                invocation.maxResultBytes = operation.maxResultBytes;
                invocations.push_back(std::move(invocation));
                indices.push_back(index);
            } catch (const std::exception& error) {
                decoded[index] = CallFailure{execution_contract::ExecutionCode::kExecutionFailed, error.what(), {}};
                encodingFailed = true;
            }
        }
        if (encodingFailed && options.failurePolicy == CallFailurePolicy::kStopPending) {
            invocations.clear();
            indices.clear();
        }
        auto results = CallImpl(
            std::move(invocations), options,
            [&](std::size_t index, execution_contract::ExecutionOutcome& outcome) {
                const auto original = indices[index];
                if (!outcome.IsSucceeded()) {
                    decoded[original] = Failure(outcome);
                    return false;
                }
                try {
                    decoded[original] = operation.decode(std::move(outcome).TakeResult());
                } catch (const std::exception& error) {
                    decoded[original] =
                        CallFailure{execution_contract::ExecutionCode::kExecutionFailed, error.what(), {}};
                }
                return std::holds_alternative<TOutput>(*decoded[original]);
            }
        );
        for (std::size_t index = 0; index < indices.size(); ++index) {
            if (!decoded[indices[index]]) {
                decoded[indices[index]] = Failure(results[index]);
            }
        }
        std::vector<CallResult<TOutput>> output;
        output.reserve(decoded.size());
        for (auto& value : decoded) {
            if (value) {
                output.push_back(std::move(*value));
            } else {
                output.emplace_back(
                    CallFailure{execution_contract::ExecutionCode::kUnavailable, "前序编码失败，未派发", {}}
                );
            }
        }
        return output;
    }
    /** @brief 有界惰性集合；准备和消费都在父activity，回调不借用这些局部闭包。
     * prepareInput(item)返回CallResult<Input>；consumeResult(index, CallResult<CompletedCall<Output>>)
     * 返回optional<CallFailure>，正常缺失表示消费成功。摘要只保留原索引、失败或真实回执。
     */
    template <typename TInput, typename TOutput, typename TWorkItem, typename TPrepare, typename TConsume>
    CallSummary Call(
        const OperationRef<TInput, TOutput>& operation, const std::vector<TWorkItem>& workItems, TPrepare prepareInput,
        TConsume consumeResult, CallOptions options = {4, CallFailurePolicy::kStopPending}
    ) const
    {
        if (!m_lazyCall) {
            throw std::logic_error("宿主尚未装配惰性Call");
        }
        CallSummary summary;
        summary.items.assign(workItems.size(), CallNotDispatched{});
        const auto prepare = [&](std::size_t index) -> CallResult<execution_contract::ExecutionCall> {
            if (!operation.encode || !operation.decode) {
                return CallFailure{execution_contract::ExecutionCode::kInvalidArgument, "操作codec不完整", {}};
            }
            auto input = prepareInput(workItems[index]);
            if (auto* failure = std::get_if<CallFailure>(&input)) {
                return std::move(*failure);
            }
            auto encoded = operation.encode(std::get<TInput>(std::move(input)));
            if (auto* failure = std::get_if<CallFailure>(&encoded)) {
                return std::move(*failure);
            }
            execution_contract::ExecutionCall invocation;
            invocation.target = operation.target;
            invocation.request.operation = operation.operation;
            invocation.request.input = std::get<execution_contract::ExecutionPayload>(std::move(encoded));
            invocation.maxResultBytes = operation.maxResultBytes;
            return invocation;
        };
        const auto consume = [&](std::size_t index, execution_contract::ExecutionOutcome& outcome) {
            auto result = [&]() -> CallResult<CompletedCall<TOutput>> {
                if (!outcome.IsSucceeded()) {
                    return Failure(outcome);
                }
                const auto& actualReceipt = std::get<ExecutionSuccess>(outcome.value).receipt;
                try {
                    auto decoded = operation.decode(std::move(outcome).TakeResult());
                    if (auto* failure = std::get_if<CallFailure>(&decoded)) {
                        return std::move(*failure);
                    }
                    return CompletedCall<TOutput>{std::get<TOutput>(std::move(decoded)), actualReceipt};
                } catch (const std::exception& error) {
                    return CallFailure{
                        execution_contract::ExecutionCode::kExecutionFailed,
                        "结果解码异常：" + std::string(error.what()),
                        {}
                    };
                }
            }();
            if (auto* failure = std::get_if<CallFailure>(&result)) {
                summary.items[index] = *failure;
            } else {
                summary.items[index] = std::get<CompletedCall<TOutput>>(result).receipt;
            }
            try {
                auto failure = consumeResult(index, std::move(result));
                if (failure) {
                    summary.items[index] = std::move(*failure);
                }
            } catch (const std::exception& error) {
                summary.items[index] = CallFailure{
                    execution_contract::ExecutionCode::kExecutionFailed,
                    "结果消费异常：" + std::string(error.what()),
                    {}
                };
            }
            return std::holds_alternative<execution_contract::ExecutionReceipt>(summary.items[index]);
        };
        auto outcomes = m_lazyCall(workItems.size(), prepare, options, consume);
        if (outcomes.size() != summary.items.size()) {
            throw std::logic_error("惰性Call返回数量与工作项不一致");
        }
        for (std::size_t index = 0; index < outcomes.size(); ++index) {
            if (std::holds_alternative<CallNotDispatched>(summary.items[index]) &&
                !std::holds_alternative<CallNotDispatched>(outcomes[index])) {
                summary.items[index] = std::move(outcomes[index]);
            }
        }
        return summary;
    }

    /** @brief 复用单次调用的集合重载，结果保持输入顺序；options.maxInFlight 必须为正。 */
    std::vector<execution_contract::ExecutionOutcome> Call(
        std::vector<execution_contract::ExecutionCall> invocations, CallOptions options = {}
    ) const;
    /** @brief Runtime 固定的根归属，只用于业务溯源，不授予执行权限。 */
    const std::string& RootTaskId() const noexcept { return m_rootTaskId; }
    /** @brief 当前调用的准确任务身份，只用于业务溯源。 */
    const std::string& TaskId() const noexcept { return m_taskId; }
    bool StopRequested() const;
    /** @brief 本次调用已接纳的最终结果上限，业务在分配/编码前据此预估；宿主仍复核实际结果。 */
    std::size_t MaxResultBytes() const noexcept { return m_maxResultBytes; }
    /** @brief 上报有界最新进度；不传递结果数据。 */
    void ReportProgress(WorkflowProgress progress) const;

private:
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
    std::size_t m_maxResultBytes;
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
