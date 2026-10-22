#include "PluginExecutionContext.h"

#include <exception>
#include <stdexcept>
#include <utility>

#include "contracts/ExecutionState.h"

namespace dcp::plugin {
using dcp::execution_contract::ExecutionFailure;

PluginExecutionContext::PluginExecutionContext(
    CallPort call, std::function<bool()> stopRequested, std::function<void(WorkflowProgress)> progress,
    LazyCallPort lazyCall, TaskIdentity identity
)
    : taskId(std::move(identity.taskId))
    , rootTaskId(std::move(identity.rootTaskId))
    , stopRequested(std::move(stopRequested))
    , m_call(std::move(call))
    , m_lazyCall(std::move(lazyCall))
    , m_progress(std::move(progress))
{
    if (!m_call || !this->stopRequested) {
        throw std::invalid_argument("工作流调用与停止入口不得为空");
    }
}

PluginCaller::PluginCaller(const PluginExecutionContext& context, std::string pluginId)
    : m_context(context)
    , m_pluginId(std::move(pluginId))
{
}

PluginCaller PluginExecutionContext::ForPlugin(std::string_view pluginId) const
{
    return PluginCaller(*this, std::string(pluginId));
}

WorkflowCall PluginCaller::MakeCall(std::string_view operation, std::string parameters) const
{
    WorkflowCall invocation;
    invocation.target.pluginId = m_pluginId;
    invocation.target.operation.assign(operation);
    invocation.inputData = std::move(parameters);
    return invocation;
}

execution_contract::ExecutionOutcome PluginCaller::Call(std::string_view operation, std::string parameters) const
{
    std::vector<WorkflowCall> invocations;
    invocations.push_back(MakeCall(operation, std::move(parameters)));
    CallOptions options;
    options.maxInFlight = 1;
    auto results = m_context.CallImpl(std::move(invocations), options, {});
    return std::move(results.front());
}

std::vector<execution_contract::ExecutionOutcome> PluginCaller::Call(
    std::string_view operation, std::vector<std::string> parameters, CallOptions options
) const
{
    std::vector<WorkflowCall> invocations;
    invocations.reserve(parameters.size());
    for (auto& parameter : parameters) {
        invocations.push_back(MakeCall(operation, std::move(parameter)));
    }
    return m_context.CallImpl(std::move(invocations), options, {});
}

CallSummary PluginCaller::Call(
    std::string_view operation, std::size_t count, InputPreparer prepareInput, ResultConsumer consumeResult,
    CallOptions options
) const
{
    if (!m_context.m_lazyCall || !prepareInput || !consumeResult) {
        throw std::invalid_argument("惰性调用准备、消费或宿主入口不得为空");
    }
    if (options.maxInFlight == 0 || (options.failurePolicy != CallFailurePolicy::kCollectAll &&
                                     options.failurePolicy != CallFailurePolicy::kStopPending)) {
        throw std::invalid_argument("Call 集合窗口或失败策略非法");
    }
    CallSummary summary;
    summary.assign(count, CallNotDispatched{});
    const auto prepare = [&](std::size_t index) -> CallResult<WorkflowCall> {
        auto parameters = prepareInput(index);
        if (auto* failure = std::get_if<CallFailure>(&parameters)) {
            return std::move(*failure);
        }
        return MakeCall(operation, std::get<std::string>(std::move(parameters)));
    };
    const auto consume = [&](std::size_t index, execution_contract::ExecutionOutcome& outcome) {
        const bool childMayContinue = outcome.ExecutionMayContinue();
        if (outcome.IsSucceeded()) {
            summary[index] = std::get<execution_contract::ExecutionSuccess>(outcome.value).receipt;
        } else {
            summary[index] = PluginExecutionContext::SummarizeFailure(outcome);
        }
        try {
            if (auto failure = consumeResult(index, std::move(outcome))) {
                failure->executionMayContinue = failure->executionMayContinue || childMayContinue;
                summary[index] = std::move(*failure);
            }
        } catch (const std::exception& error) {
            summary[index] = CallFailure{
                execution_contract::ExecutionCode::kExecutionFailed,
                "结果消费异常：" + std::string(error.what()),
                {},
                std::nullopt,
                childMayContinue
            };
        }
        return std::holds_alternative<execution_contract::ExecutionReceipt>(summary[index]);
    };
    auto outcomes = m_context.m_lazyCall(count, prepare, options, consume);
    if (outcomes.size() != summary.size()) {
        throw std::logic_error("惰性 Call 返回数量与工作项不一致");
    }
    for (std::size_t index = 0; index < outcomes.size(); ++index) {
        if (std::holds_alternative<CallNotDispatched>(summary[index])) {
            summary[index] = std::move(outcomes[index]);
        }
    }
    return summary;
}

CallFailure PluginExecutionContext::SummarizeFailure(const execution_contract::ExecutionOutcome& outcome)
{
    const auto& failure = std::get<ExecutionFailure>(outcome.value);
    return {failure.code, outcome.message, failure.diagnostics, failure.externalCode, outcome.ExecutionMayContinue()};
}

std::vector<execution_contract::ExecutionOutcome> PluginExecutionContext::CallImpl(
    std::vector<WorkflowCall> invocations, CallOptions options, CallObserver observer
) const
{
    if (options.maxInFlight == 0 || (options.failurePolicy != CallFailurePolicy::kCollectAll &&
                                     options.failurePolicy != CallFailurePolicy::kStopPending)) {
        throw std::invalid_argument("Call 集合窗口或失败策略非法");
    }
    const auto count = invocations.size();
    std::vector<execution_contract::ExecutionOutcome> results;
    if (m_call) {
        results = m_call(std::move(invocations), options, std::move(observer));
    }
    if (results.size() != count) {
        results.clear();
        for (std::size_t index = 0; index < count; ++index) {
            results.push_back(execution_contract::ExecutionOutcome::Failed(
                execution_contract::ExecutionCode::kInternal, "调用结果数量与输入不一致"
            ));
        }
    }
    return results;
}

bool PluginExecutionContext::StopRequested() const
{
    return stopRequested && stopRequested();
}

void PluginExecutionContext::ReportProgress(WorkflowProgress progress) const
{
    if (!execution_contract::IsValidExecutionProgress(progress.stage, progress.completed, progress.total)) {
        throw std::invalid_argument("工作流进度超出长度或数量范围");
    }
    if (m_progress) {
        m_progress(std::move(progress));
    }
}

bool PluginExecutionContext::ReduceWorkingMemoryTo(std::size_t bytes) const
{
    return !m_reduceWorkingMemory || m_reduceWorkingMemory(bytes);
}

}  // namespace dcp::plugin
