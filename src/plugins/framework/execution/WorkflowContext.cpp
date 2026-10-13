#include "plugins/framework/WorkflowContext.h"

#include <exception>
#include <stdexcept>
#include <utility>

#include "contracts/ValueFormat.h"

namespace dcp::plugin {
using dcp::execution_contract::ExecutionFailure;

WorkflowContext::WorkflowContext(
    CallPort call, std::function<bool()> stopRequested, std::function<void(WorkflowProgress)> progress,
    LazyCallPort lazyCall, std::size_t maxResultSize, std::string rootTaskId, std::string taskId
)
    : m_rootTaskId(std::move(rootTaskId))
    , m_taskId(std::move(taskId))
    , m_call(std::move(call))
    , m_lazyCall(std::move(lazyCall))
    , m_stopRequested(std::move(stopRequested))
    , m_progress(std::move(progress))
    , m_maxResultSize(maxResultSize)
{
    if (!m_call || !m_stopRequested || m_maxResultSize == 0) {
        throw std::invalid_argument("工作流调用与停止入口不得为空");
    }
}

PluginCaller::PluginCaller(const WorkflowContext& context, std::string pluginId)
    : m_context(context)
    , m_pluginId(std::move(pluginId))
{
}

PluginCaller WorkflowContext::ForPlugin(std::string_view pluginId) const
{
    if (!IsValidIdentifier(pluginId)) {
        throw std::invalid_argument("逻辑插件标识必须为规范小写标识");
    }
    return PluginCaller(*this, std::string(pluginId));
}

std::size_t PluginCaller::ResultBudget(std::optional<std::size_t> requested) const
{
    const auto budget = requested.value_or(m_context.MaxResultSize());
    if (budget == 0) {
        throw std::invalid_argument("子调用结果预算必须为正");
    }
    return budget;
}

execution_contract::ExecutionCall PluginCaller::MakeCall(
    std::string_view operation, std::string parameters, std::size_t maxResultSize
) const
{
    execution_contract::ExecutionCall invocation;
    invocation.target.pluginId = m_pluginId;
    invocation.request.operation.assign(operation);
    invocation.request.inputEncoding = PayloadEncoding::kUnspecified;
    invocation.request.inputData = std::move(parameters);
    invocation.maxResultSize = maxResultSize;
    return invocation;
}

execution_contract::ExecutionOutcome PluginCaller::Call(
    std::string_view operation, std::string parameters, std::optional<std::size_t> maxResultSize
) const
{
    std::vector<execution_contract::ExecutionCall> invocations;
    invocations.push_back(MakeCall(operation, std::move(parameters), ResultBudget(maxResultSize)));
    CallOptions options;
    options.maxInFlight = 1;
    auto results = m_context.CallImpl(std::move(invocations), options, {});
    return std::move(results.front());
}

execution_contract::ExecutionCall PluginCaller::MakeCall(
    std::string_view operation, PreparedChildCall parameters, std::size_t maxResultSize
) const
{
    if (parameters.remainingTimeout && *parameters.remainingTimeout == 0) {
        throw std::invalid_argument("子调用剩余期限必须为正");
    }
    auto invocation = MakeCall(operation, std::move(parameters.inputData), maxResultSize);
    if (parameters.remainingTimeout) {
        invocation.remainingTimeout = *parameters.remainingTimeout;
    }
    return invocation;
}

execution_contract::ExecutionOutcome PluginCaller::Call(
    std::string_view operation, PreparedChildCall parameters, std::optional<std::size_t> maxResultSize
) const
{
    std::vector<execution_contract::ExecutionCall> invocations;
    invocations.push_back(MakeCall(operation, std::move(parameters), ResultBudget(maxResultSize)));
    CallOptions options;
    options.maxInFlight = 1;
    auto results = m_context.CallImpl(std::move(invocations), options, {});
    return std::move(results.front());
}

std::vector<execution_contract::ExecutionOutcome> PluginCaller::Call(
    std::string_view operation, std::vector<std::string> parameters, CallOptions options,
    std::optional<std::size_t> maxResultSize
) const
{
    const auto budget = ResultBudget(maxResultSize ? maxResultSize : options.maxResultSize);
    std::vector<execution_contract::ExecutionCall> invocations;
    invocations.reserve(parameters.size());
    for (auto& parameter : parameters) {
        invocations.push_back(MakeCall(operation, std::move(parameter), budget));
    }
    return m_context.CallImpl(std::move(invocations), options, {});
}

CallSummary PluginCaller::Call(
    std::string_view operation, std::size_t count, InputPreparer prepareInput, ResultConsumer consumeResult,
    CallOptions options, std::optional<std::size_t> maxResultSize
) const
{
    if (!prepareInput) {
        throw std::invalid_argument("惰性调用准备入口不得为空");
    }
    PreparedInputPreparer prepare = [prepareInput =
                                         std::move(prepareInput)](std::size_t index) -> CallResult<PreparedChildCall> {
        auto input = prepareInput(index);
        if (auto* failure = std::get_if<CallFailure>(&input)) {
            return std::move(*failure);
        }
        return PreparedChildCall{std::get<std::string>(std::move(input)), std::nullopt};
    };
    if (maxResultSize) {
        options.maxResultSize = maxResultSize;
    }
    return Call(operation, count, std::move(prepare), std::move(consumeResult), options);
}

CallSummary PluginCaller::Call(
    std::string_view operation, std::size_t count, PreparedInputPreparer prepareInput, ResultConsumer consumeResult,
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
    const auto budget = ResultBudget(options.maxResultSize);
    CallSummary summary;
    summary.items.assign(count, CallNotDispatched{});
    const auto prepare = [&](std::size_t index) -> CallResult<WorkflowContext::PreparedInvocation> {
        auto parameters = prepareInput(index);
        if (auto* failure = std::get_if<CallFailure>(&parameters)) {
            return std::move(*failure);
        }
        auto input = std::get<PreparedChildCall>(std::move(parameters));
        const auto remaining = input.remainingTimeout;
        return WorkflowContext::PreparedInvocation{MakeCall(operation, std::move(input), budget), remaining};
    };
    const auto consume = [&](std::size_t index, execution_contract::ExecutionOutcome& outcome) {
        if (outcome.IsSucceeded()) {
            summary.items[index] = std::get<execution_contract::ExecutionSuccess>(outcome.value).receipt;
        } else {
            summary.items[index] = WorkflowContext::Failure(outcome);
        }
        try {
            if (auto failure = consumeResult(index, std::move(outcome))) {
                summary.items[index] = std::move(*failure);
            }
        } catch (const std::exception& error) {
            summary.items[index] = CallFailure{
                execution_contract::ExecutionCode::kExecutionFailed, "结果消费异常：" + std::string(error.what()), {}
            };
        }
        return std::holds_alternative<execution_contract::ExecutionReceipt>(summary.items[index]);
    };
    auto outcomes = m_context.m_lazyCall(count, prepare, options, consume);
    if (outcomes.size() != summary.items.size()) {
        throw std::logic_error("惰性 Call 返回数量与工作项不一致");
    }
    for (std::size_t index = 0; index < outcomes.size(); ++index) {
        if (std::holds_alternative<CallNotDispatched>(summary.items[index])) {
            summary.items[index] = std::move(outcomes[index]);
        }
    }
    return summary;
}

CallFailure WorkflowContext::Failure(const execution_contract::ExecutionOutcome& outcome)
{
    const auto& failure = std::get<ExecutionFailure>(outcome.value);
    return {failure.code, outcome.message, failure.diagnostics, failure.externalCode, outcome.ExecutionMayContinue()};
}

std::vector<execution_contract::ExecutionOutcome> WorkflowContext::CallImpl(
    std::vector<execution_contract::ExecutionCall> invocations, CallOptions options, CallObserver observer
) const
{
    if (options.maxInFlight == 0 || (options.failurePolicy != CallFailurePolicy::kCollectAll &&
                                     options.failurePolicy != CallFailurePolicy::kStopPending)) {
        throw std::invalid_argument("Call 集合窗口或失败策略非法");
    }
    const auto count = invocations.size();
    auto results = m_call(std::move(invocations), options, std::move(observer));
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

bool WorkflowContext::StopRequested() const
{
    return m_stopRequested();
}

void WorkflowContext::ReportProgress(WorkflowProgress progress) const
{
    if (!execution_contract::IsValidExecutionProgress(progress.stage, progress.completed, progress.total)) {
        throw std::invalid_argument("工作流进度超出长度或数量范围");
    }
    if (m_progress) {
        m_progress(std::move(progress));
    }
}

}  // namespace dcp::plugin
