
#include "ChildCallGateway.h"

#include <chrono>
#include <mutex>
#include <stdexcept>
#include <utility>

#include "DataExecutionFailure.h"
#include "infra/log/Log.h"

namespace dcp::plugin {
using dcp::execution_contract::ExecutionSuccess;
namespace {
using execution_contract::ExecutionCode;
using execution_contract::ExecutionOutcome;
/** @brief 零字节也持有父退出租约；来源及回调捕获覆盖真实通信尾部。 */
struct ChildRequest
{
    std::shared_ptr<ExecutionExitLease> parentLease;
    std::shared_ptr<data::ProducerDataStore> store;
    std::optional<data::DataReference> source;
    execution_contract::ExecutionDone done;
    std::mutex mutex;
    bool completed = false;
    ~ChildRequest()
    {
        done = {};
        if (source) {
            store->ReleaseSource(*source);
        }
    }
    void Complete(ExecutionOutcome result)
    {
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (completed) {
                return;
            }
            completed = true;
        }
        done(std::move(result));
    }
};
}  // namespace
ChildCallGateway::ChildCallGateway(
    WorkflowInvokePort invoke, data::DataReadPort readData, std::shared_ptr<data::ProducerDataStore> store,
    std::shared_ptr<ExecutionTracker> executions
)
    : m_invoke(std::move(invoke))
    , m_readData(std::move(readData))
    , m_store(std::move(store))
    , m_executions(std::move(executions))
{
    if (!m_invoke || !m_store || !m_executions) {
        throw std::invalid_argument("子调用网关缺少调用端口、数据存储或父执行账本");
    }
}
WorkflowCancellation ChildCallGateway::Invoke(
    execution_contract::ChildInvocation invocation, execution_contract::ExecutionDone done
) const
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(invocation.remainingTimeoutMs);
    auto request = std::make_shared<ChildRequest>();
    request->done = std::move(done);
    request->store = m_store;
    if (invocation.callerTaskId.empty()) {
        request->Complete(ExecutionOutcome::Rejected(ExecutionCode::kInvalidArgument, "工作流子数据缺少父scope"));
        return {};
    }
    request->parentLease = m_executions->Retain(invocation.callerTaskId);
    if (!request->parentLease) {
        request->Complete(ExecutionOutcome::Rejected(ExecutionCode::kCancelled, "父scope已退出"));
        return {};
    }
    invocation.expectedNodeInstanceId = request->parentLease->NodeInstanceId();
    if (auto failure = m_store->Externalize(
            invocation.request.input, request->parentLease->NodeInstanceId(), deadline, request->parentLease,
            data::DataOrigin{request->parentLease->RootTaskId(), invocation.callerTaskId},
            data::DataPublishMode::kDelegateConsumption
        )) {
        request->Complete(
            ExecutionOutcome::Rejected(ExecutionCode::kUnavailable, "子输入数据发布失败：" + failure->message)
        );
        return {};
    }
    const auto current = m_executions->Find(invocation.callerTaskId);
    if (!current || current->stopReason || current->terminalCode) {
        m_store->CancelTask(invocation.callerTaskId);
        request->Complete(ExecutionOutcome::Rejected(ExecutionCode::kCancelled, "子输入发布期间父scope已终止"));
        return {};
    }
    if (const auto* reference = invocation.request.input.Reference()) {
        request->source = *reference;
    }
    try {
        return m_invoke(std::move(invocation), [request](ExecutionOutcome result) {
            request->Complete(std::move(result));
        });
    } catch (...) {
        request->Complete(ExecutionOutcome::Rejected(ExecutionCode::kInternal, "子调用通信边界发生异常"));
        return {};
    }
}
ExecutionOutcome ChildCallGateway::MaterializeResult(
    ExecutionOutcome outcome, const std::string& parent, std::chrono::steady_clock::time_point deadline
) const
{
    if (!outcome.IsSucceeded() || std::get<ExecutionSuccess>(outcome.value).result.IsInline()) {
        return outcome;
    }
    if (!m_readData) {
        return ExecutionOutcome::Failed(ExecutionCode::kUnavailable, "子结果缺少数据读取端口");
    }
    const auto parentLease = m_executions->Retain(parent);
    if (!parentLease) {
        return ExecutionOutcome::Failed(ExecutionCode::kCancelled, "父任务已退出");
    }
    auto stop = [executions = m_executions, parent] {
        const auto current = executions->Find(parent);
        return !current || current->stopReason.has_value() || current->terminalCode.has_value();
    };
    auto acquired = m_readData(
        *std::get<ExecutionSuccess>(outcome.value).result.Reference(), parentLease->NodeInstanceId(), deadline,
        std::move(stop)
    );
    if (auto* failure = std::get_if<data::DataFailure>(&acquired)) {
        return ExecutionOutcome::Failed(ClassifyDataFailure(failure->code), "子结果获取失败：" + failure->message);
    }
    auto& dataLease = std::get<data::DataReadLease>(acquired);
    auto bytes = dataLease.ReadAll();
    if (auto* failure = std::get_if<data::DataFailure>(&bytes)) {
        return ExecutionOutcome::Failed(ClassifyDataFailure(failure->code), "子结果校验失败：" + failure->message);
    }
    const auto message = outcome.message;
    const auto receipt = std::get<ExecutionSuccess>(outcome.value).receipt;
    auto payload = std::move(outcome).TakeResult();
    auto consumption = payload.TakeConsumption();
    payload.Materialize(std::get<std::string>(std::move(bytes)));
    if (consumption && dataLease.ConfirmConsumption(std::move(*consumption))) {
        WARNLOG("子结果拥有字节后的消费确认失败，由发布期限回收兜底");
    }
    return ExecutionOutcome::Succeeded(std::move(payload), message, receipt);
}
}  // namespace dcp::plugin
