#include "plugins/framework/WorkflowContext.h"

#include <stdexcept>
#include <utility>

namespace dcp::plugin {
using dcp::execution_contract::ExecutionFailure;

WorkflowContext::WorkflowContext(
    CallPort call, std::function<bool()> stopRequested, std::function<void(WorkflowProgress)> progress,
    LazyCallPort lazyCall, std::size_t maxResultBytes, std::string rootTaskId, std::string taskId
)
    : m_rootTaskId(std::move(rootTaskId))
    , m_taskId(std::move(taskId))
    , m_call(std::move(call))
    , m_lazyCall(std::move(lazyCall))
    , m_stopRequested(std::move(stopRequested))
    , m_progress(std::move(progress))
    , m_maxResultBytes(maxResultBytes)
{
    if (!m_call || !m_stopRequested || m_maxResultBytes == 0) {
        throw std::invalid_argument("工作流调用与停止入口不得为空");
    }
}

execution_contract::ExecutionOutcome WorkflowContext::Call(execution_contract::ExecutionCall invocation) const
{
    std::vector<execution_contract::ExecutionCall> invocations;
    invocations.push_back(std::move(invocation));
    CallOptions options;
    options.maxInFlight = 1;
    auto results = Call(std::move(invocations), options);
    return std::move(results.front());
}

std::vector<execution_contract::ExecutionOutcome> WorkflowContext::Call(
    std::vector<execution_contract::ExecutionCall> invocations, CallOptions options
) const
{
    return CallImpl(std::move(invocations), options, {});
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
