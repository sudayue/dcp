#include "PluginExecutionContext.h"

#include <exception>
#include <stdexcept>
#include <utility>

#include "PluginContextPorts.h"
#include "contracts/ExecutionState.h"

namespace dcp::plugin {
using dcp::execution_contract::ExecutionFailure;

PluginExecutionContext::PluginExecutionContext(PluginContextPorts& ports)
    : taskId(std::move(ports.identity.taskId))
    , rootTaskId(std::move(ports.identity.rootTaskId))
    , m_ports(&ports)
{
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

namespace {
WorkflowCall MakeCall(std::string_view pluginId, std::string_view operation, std::string parameters)
{
    WorkflowCall invocation;
    invocation.target.pluginId = pluginId;
    invocation.target.operation.assign(operation);
    invocation.inputData = std::move(parameters);
    return invocation;
}
}  // namespace

execution_contract::ExecutionOutcome PluginCaller::Call(std::string_view operation, std::string parameters) const
{
    std::vector<WorkflowCall> invocations;
    invocations.push_back(MakeCall(m_pluginId, operation, std::move(parameters)));
    CallOptions options;
    options.maxInFlight = 1;
    auto results = PluginContextPorts::CallChildren(m_context.m_ports, std::move(invocations), options);
    return std::move(results.front());
}

std::vector<execution_contract::ExecutionOutcome> PluginCaller::Call(
    std::string_view operation, std::vector<std::string> parameters, CallOptions options
) const
{
    std::vector<WorkflowCall> invocations;
    invocations.reserve(parameters.size());
    for (auto& parameter : parameters) {
        invocations.push_back(MakeCall(m_pluginId, operation, std::move(parameter)));
    }
    return PluginContextPorts::CallChildren(m_context.m_ports, std::move(invocations), options);
}

CallSummary PluginCaller::Call(
    std::string_view operation, std::size_t count, InputPreparer prepareInput, ResultConsumer consumeResult,
    CallOptions options
) const
{
    if (!m_context.m_ports || !m_context.m_ports->lazyCall || !prepareInput || !consumeResult) {
        throw std::invalid_argument("惰性调用准备、消费或宿主入口不得为空");
    }
    if (options.maxInFlight == 0 || (options.failurePolicy != CallFailurePolicy::kCollectAll &&
                                     options.failurePolicy != CallFailurePolicy::kStopPending)) {
        throw std::invalid_argument("Call 集合窗口或失败策略非法");
    }
    const auto prepare = [&](std::size_t index) -> CallResult<WorkflowCall> {
        auto parameters = prepareInput(index);
        if (auto* failure = std::get_if<CallFailure>(&parameters)) {
            return std::move(*failure);
        }
        return MakeCall(m_pluginId, operation, std::get<std::string>(std::move(parameters)));
    };
    const auto consume = [&](std::size_t index, execution_contract::ExecutionOutcome& outcome) {
        const bool childMayContinue = outcome.ExecutionMayContinue();
        CallItemSummary summary;
        if (outcome.IsSucceeded()) {
            summary = std::get<execution_contract::ExecutionSuccess>(outcome.value).receipt;
        } else {
            summary = SummarizeCallFailure(outcome);
        }
        try {
            if (auto failure = consumeResult(index, std::move(outcome))) {
                failure->executionMayContinue = failure->executionMayContinue || childMayContinue;
                summary = std::move(*failure);
            }
        } catch (const std::exception& error) {
            summary = CallFailure{
                .code = execution_contract::ExecutionCode::kExecutionFailed,
                .message = "结果消费异常：" + std::string(error.what()),
                .diagnostics = {},
                .externalCode = std::nullopt,
                .executionMayContinue = childMayContinue
            };
        }
        return summary;
    };
    auto outcomes = m_context.m_ports->lazyCall(count, prepare, options, consume);
    if (outcomes.size() != count) {
        throw std::logic_error("惰性 Call 返回数量与工作项不一致");
    }
    return outcomes;
}

CallFailure SummarizeCallFailure(const execution_contract::ExecutionOutcome& outcome)
{
    const auto& failure = std::get<ExecutionFailure>(outcome.value);
    return {failure.code, outcome.message, failure.diagnostics, failure.externalCode, outcome.ExecutionMayContinue()};
}

std::vector<execution_contract::ExecutionOutcome> PluginContextPorts::CallChildren(
    const PluginContextPorts* ports, std::vector<WorkflowCall> invocations, CallOptions options
)
{
    if (options.maxInFlight == 0 || (options.failurePolicy != CallFailurePolicy::kCollectAll &&
                                     options.failurePolicy != CallFailurePolicy::kStopPending)) {
        throw std::invalid_argument("Call 集合窗口或失败策略非法");
    }
    const auto count = invocations.size();
    std::vector<execution_contract::ExecutionOutcome> results;
    if (ports && ports->call) {
        results = ports->call(std::move(invocations), options, {});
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
    return m_ports && m_ports->stopRequested && m_ports->stopRequested();
}

void PluginExecutionContext::ReportProgress(WorkflowProgress progress) const
{
    if (!execution_contract::IsValidExecutionProgress(progress.stage, progress.completed, progress.total)) {
        throw std::invalid_argument("工作流进度超出长度或数量范围");
    }
    if (m_ports && m_ports->progress) {
        m_ports->progress(std::move(progress));
    }
}
}  // namespace dcp::plugin
