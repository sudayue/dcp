
#include "PluginRuntime.h"

#include <algorithm>
#include <condition_variable>
#include <exception>
#include <mutex>
#include <stdexcept>
#include <utility>

#include "infra/identity/Uuid.h"
#include "infra/log/Log.h"

namespace dcp::plugin {
namespace {
using execution_contract::ExecutionCode;
using execution_contract::ExecutionOutcome;
using Clock = std::chrono::steady_clock;
}  // namespace

struct PluginRuntime::RequestTails
{
    std::mutex mutex;
    std::condition_variable condition;
    std::size_t live = 0;
};

/** @brief 不反向拥有运行机制；完成通道及数据能力延续真实尾部，退出租约最后析构。 */
struct PluginRuntime::Request
{
    std::shared_ptr<ExecutionExitLease> executionLease;
    std::shared_ptr<RuntimeAdmissionLease> inputLease;
    std::shared_ptr<RequestTails> tails;
    std::shared_ptr<ExecutionTracker> executions;
    std::shared_ptr<data::ProducerDataStore> dataStore;
    std::optional<execution_contract::TaskScope> scope;
    PayloadSchema outputSchema;
    PluginSelection selected;
    std::string instanceId;
    data::DataTimePoint deadline;
    std::size_t maxResultBytes = 0;
    execution_contract::ExecutionDone done;
    std::mutex mutex;
    bool completed = false;

    explicit Request(std::shared_ptr<RequestTails> state, execution_contract::ExecutionDone completion)
        : tails(std::move(state))
        , done(std::move(completion))
    {
        std::lock_guard<std::mutex> lock(tails->mutex);
        ++tails->live;
    }
    ~Request()
    {
        // done 可能拥有整个 RPC Reply；先销毁完成捕获及输入，再报告请求尾部退出。
        done = {};
        inputLease.reset();
        dataStore.reset();
        executionLease.reset();
        std::lock_guard<std::mutex> lock(tails->mutex);
        --tails->live;
        tails->condition.notify_all();
    }
    void Complete(ExecutionOutcome outcome)
    {
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (completed) {
                return;
            }
            completed = true;
        }
        try {
            if (outcome.IsSucceeded()) {
                const auto& payload = outcome.Result();
                if (!payload.IsInline()) {
                    outcome = ExecutionOutcome::Failed(
                        ExecutionCode::kInternal, "执行器必须交付拥有的业务字节，数据引用由运行时发布"
                    );
                } else {
                    outcome = execution_contract::PrepareExecutionResult(
                        std::move(outcome), selected, outputSchema, instanceId
                    );
                }
            }
            if (outcome.IsSucceeded()) {
                const auto message = outcome.Message();
                const auto receipt = outcome.Receipt();
                auto payload = std::move(outcome).TakeResult();
                if (payload.ByteSize() > maxResultBytes) {
                    outcome = ExecutionOutcome::Failed(ExecutionCode::kExecutionFailed, "执行结果超过大小限制");
                } else {
                    if (dataStore && scope) {
                        if (auto failure = dataStore->Externalize(
                                payload, scope->nodeInstanceId, deadline, executionLease, scope
                            )) {
                            outcome = ExecutionOutcome::Failed(
                                ExecutionCode::kUnavailable, "输出数据发布失败：" + failure->message
                            );
                        } else {
                            outcome = ExecutionOutcome::Succeeded(std::move(payload), message, receipt);
                        }
                    } else {
                        outcome = ExecutionOutcome::Succeeded(std::move(payload), message, receipt);
                    }
                }
            }
        } catch (const std::exception& error) {
            outcome = ExecutionOutcome::Failed(ExecutionCode::kInternal, "输出处理异常：" + std::string(error.what()));
        } catch (...) {
            outcome = ExecutionOutcome::Failed(ExecutionCode::kInternal, "输出处理发生未知异常");
        }
        if (outcome.IsSucceeded() && Clock::now() >= deadline) {
            if (scope) {
                executions->Cancel(*scope, ExecutionCode::kTimeout);
            }
            outcome = ExecutionOutcome::Failed(ExecutionCode::kTimeout, "结果发布期间调用期限已过");
        }
        if (executionLease && scope) {
            const bool wasNotStarted = outcome.WasNotStarted();
            const auto finalCode = executionLease->Complete(outcome.Code());
            if (finalCode != outcome.Code()) {
                const auto current = executions->Find(*scope);
                const bool mayContinue = current && current->phase < execution_contract::ExecutionPhase::kReturned;
                outcome = ExecutionOutcome::Failed(finalCode, "执行完成前已请求结束", {}, std::nullopt, mayContinue);
                if (wasNotStarted) {
                    outcome.ConfirmNotStarted();
                }
            }
            if (scope && dataStore && executionLease->StopRequested()) {
                try {
                    dataStore->CancelScope(*scope);
                } catch (...) {
                    ERRLOG("结果终止后的数据撤销异常，仍交付已提交结果");
                }
            }
        }
        // 完成权在输出处理之前已领取，任何回调异常都不能再次交付。
        try {
            done(std::move(outcome));
        } catch (...) {
            ERRLOG("插件统一执行入口完成通知异常");
        }
    }
    void Reject(ExecutionCode code, std::string message)
    {
        auto outcome = ExecutionOutcome::Rejected(code, std::move(message));
        if (executionLease) {
            executionLease->Returned();
        }
        Complete(std::move(outcome));
    }
};

PluginRuntime::PluginRuntime(
    std::unique_ptr<ComputeRuntime> compute, std::unique_ptr<WorkflowRuntime> workflow, PluginRuntimeOptions options
)
    : m_compute(std::move(compute))
    , m_workflow(std::move(workflow))
    , m_options(std::move(options))
    , m_advertisement(MakePluginAdvertisement(m_options.descriptor, m_options.policy))
    , m_tails(std::make_shared<RequestTails>())
{
    ValidateMechanisms();
}

PluginRuntime::PluginRuntime(
    std::unique_ptr<PluginExecutor> executor, ComputeRuntimeOptions options, PluginDescriptor descriptor,
    std::string instanceName
)
    : m_tails(std::make_shared<RequestTails>())
{
    m_options.descriptor = std::move(descriptor);
    m_options.instanceId = options.instanceId;
    m_options.instanceName = std::move(instanceName);
    m_options.policy = {
        MakePluginAdvertisement(m_options.descriptor).enabledOperations, options.maxRunning + options.maxQueued
    };
    m_options.admission = options.admission ? options.admission
                                            : std::make_shared<RuntimeAdmission>(
                                                  m_options.policy.maxLiveSessions,
                                                  options.maxQueuedBytes + options.maxPayloadBytes * options.maxRunning
                                              );
    m_options.activity = options.activity ? options.activity : std::make_shared<RuntimeActivity>(options.maxRunning);
    m_options.executions = std::make_shared<ExecutionTracker>();
    m_options.shutdown = options.shutdown;
    options.admission = m_options.admission;
    options.activity = m_options.activity;
    m_compute = std::make_unique<ComputeRuntime>(std::move(executor), std::move(options));
    m_advertisement = MakePluginAdvertisement(m_options.descriptor, m_options.policy);
    ValidateMechanisms();
}

PluginRuntime::~PluginRuntime() = default;

void PluginRuntime::ValidateMechanisms() const
{
    if (const auto error = ValidatePluginAdvertisement(m_advertisement)) {
        throw std::invalid_argument(*error);
    }
    if (!IsValidUuid(m_options.instanceId) || m_options.instanceName.empty() || m_options.instanceName.size() > 128 ||
        m_options.instanceName.find('\0') != std::string::npos || !m_options.executions || !m_options.admission ||
        !m_options.activity || !m_options.shutdown) {
        throw std::invalid_argument("插件实例身份、账本或停止信号非法");
    }
    for (const auto& capability : m_advertisement.enabledOperations) {
        const auto* operation = FindPluginOperation(m_advertisement.definition, capability.operation);
        if ((operation->kind == PluginOperationKind::kCompute && !m_compute) ||
            (operation->kind == PluginOperationKind::kWorkflow && !m_workflow)) {
            throw std::invalid_argument("已启用操作缺少对应执行器");
        }
    }
    if (!m_compute) {
        return;
    }
    const auto& limits = m_compute->Limits();
    const auto& declared = m_advertisement.definition.limits;
    if (m_compute->InstanceId() != m_options.instanceId || limits.maxRunning > declared.maxRunning ||
        limits.maxQueued > declared.maxQueued || limits.maxQueuedBytes > declared.maxQueuedBytes ||
        limits.maxPayloadBytes > declared.maxInputBytes || limits.maxResultBytes > declared.maxResultBytes ||
        (!m_workflow && m_advertisement.maxLiveSessions > limits.maxRunning + limits.maxQueued) ||
        std::any_of(
            m_advertisement.enabledOperations.begin(), m_advertisement.enabledOperations.end(),
            [&](const auto& capability) {
                return capability.maxInputBytes > limits.maxPayloadBytes ||
                       capability.maxResultBytes > limits.maxResultBytes;
            }
        )) {
        throw std::invalid_argument("插件登记与运行机制实际容量不一致");
    }
}

void PluginRuntime::Execute(
    std::string expectedInstanceId, execution_contract::ExecutionInvocation invocation, data::DataTimePoint deadline,
    execution_contract::ExecutionDone done
)
{
    auto request = std::make_shared<Request>(m_tails, std::move(done));
    request->deadline = deadline;
    request->executions = m_options.executions;
    request->dataStore = m_options.dataStore;
    request->maxResultBytes = invocation.maxResultBytes;
    try {
        if (expectedInstanceId != m_options.instanceId) {
            request->Reject(ExecutionCode::kInstanceMismatch, "Plugin 执行实例失配");
            return;
        }
        const auto& target = invocation.target;
        if (target.pluginId != m_advertisement.definition.pluginId ||
            target.version != m_advertisement.definition.version ||
            target.packageDigest != m_advertisement.definition.packageDigest) {
            request->Reject(ExecutionCode::kNotFound, "固定实现或发布与当前插件不一致");
            return;
        }
        const auto selected = execution_contract::MakePluginSelection(invocation);
        request->selected = selected;
        request->instanceId = m_options.instanceId;
        const auto* operation = FindPluginOperation(m_advertisement.definition, selected.operation);
        if (!operation || !(operation->input == selected.input)) {
            request->Reject(ExecutionCode::kInvalidArgument, "操作或输入 schema 与登记合同不一致");
            return;
        }
        if (!MatchesPluginAdvertisement(
                m_advertisement, selected, invocation.request.input.ByteSize(), invocation.maxResultBytes
            )) {
            request->Reject(ExecutionCode::kUnavailable, "操作未启用或超过本实例实际字节预算");
            return;
        }
        request->outputSchema = operation->output;
        request->scope = invocation.request.scope;
        const auto& scope = request->scope;
        if ((operation->kind == PluginOperationKind::kWorkflow ||
             operation->visibility == PluginOperationVisibility::kInternal) &&
            !scope) {
            request->Reject(ExecutionCode::kInvalidArgument, "Workflow 和内部操作缺少控制授权 scope");
            return;
        }
        if (scope && (scope->pluginInstanceId != m_options.instanceId || scope->kind != operation->kind)) {
            request->Reject(ExecutionCode::kInstanceMismatch, "插件执行 scope 的身份或类别不符");
            return;
        }
        if (scope) {
            if (!m_options.authorize) {
                request->Reject(ExecutionCode::kInvalidArgument, "插件宿主未装配本机执行确认");
                return;
            }
            const auto authorizationStarted = Clock::now();
            if (auto failure = m_options.authorize(invocation)) {
                request->Reject(failure->Code(), failure->Message());
                return;
            }
            // 确认端口可缩短父绑定预算；不能恢复为调用者最初提交的较长期限。
            deadline =
                std::min(deadline, authorizationStarted + std::chrono::milliseconds(invocation.remainingTimeoutMs));
            request->deadline = deadline;
            request->executionLease = m_options.executions->Admit(*scope);
            if (!request->executionLease) {
                request->Reject(ExecutionCode::kNotDispatched, "执行记录容量不足或scope重复");
                return;
            }
        }
        request->inputLease = m_options.admission->AcquireInputs(invocation.request.input.ByteSize());
        if (!request->inputLease) {
            request->Reject(ExecutionCode::kUnavailable, "插件输入真实副本容量不足或正在停止");
            return;
        }
        PluginExecutionBudget budget;
        budget.deadline = deadline;
        budget.maxResultBytes = invocation.maxResultBytes;
        budget.executionLease = request->executionLease;
        budget.preparedInputLease = request->inputLease;
        budget.stopRequested = [lease = request->executionLease, shutdown = m_options.shutdown] {
            return (lease && lease->StopRequested()) || shutdown->Deadline() != Clock::time_point::max();
        };
        if (!invocation.request.input.IsInline()) {
            if (!scope || !m_options.readData) {
                request->Reject(ExecutionCode::kUnavailable, "插件未装配DataRef直取");
                return;
            }
            auto acquired = m_options.readData(
                *invocation.request.input.Reference(), scope->nodeInstanceId, deadline, budget.stopRequested
            );
            if (auto* failure = std::get_if<data::DataFailure>(&acquired)) {
                request->Reject(ExecutionCode::kExecutionFailed, "输入数据获取失败：" + failure->message);
                return;
            }
            auto bytes = std::get<data::DataReadLease>(acquired).ReadAll();
            if (auto* failure = std::get_if<data::DataFailure>(&bytes)) {
                request->Reject(ExecutionCode::kExecutionFailed, "输入数据校验失败：" + failure->message);
                return;
            }
            invocation.request.input.body = std::get<std::string>(std::move(bytes));
        }
        if (Clock::now() >= deadline || budget.stopRequested()) {
            const auto code = Clock::now() >= deadline ? ExecutionCode::kTimeout : ExecutionCode::kCancelled;
            request->Reject(code, "输入准备期间已请求结束");
            return;
        }
        auto completion = [request](ExecutionOutcome result) { request->Complete(std::move(result)); };
        if (operation->kind == PluginOperationKind::kWorkflow) {
            m_workflow->CalculateAsync(std::move(invocation.request), std::move(budget), std::move(completion));
        } else {
            m_compute->CalculateAsync(std::move(invocation.request), std::move(budget), std::move(completion));
        }
    } catch (const std::exception& error) {
        request->Reject(ExecutionCode::kInternal, "无法发起插件执行：" + std::string(error.what()));
    } catch (...) {
        request->Reject(ExecutionCode::kInternal, "插件执行边界发生未知异常");
    }
}

std::shared_ptr<RuntimeAdmissionLease> PluginRuntime::AcquireWireInput(std::size_t bytes)
{
    return m_options.admission->AcquireInputs(bytes);
}
bool PluginRuntime::Cancel(const execution_contract::TaskScope& scope, ExecutionCode reason)
{
    const bool accepted = m_options.executions->Cancel(scope, reason);
    if (accepted && m_options.dataStore) {
        m_options.dataStore->CancelScope(scope);
    }
    if (accepted && m_compute && scope.kind == PluginOperationKind::kCompute) {
        m_compute->Cancel(scope, reason);
    }
    return accepted;
}
std::optional<execution_contract::ExecutionState> PluginRuntime::Find(const execution_contract::TaskScope& scope) const
{
    return m_options.executions->Find(scope);
}
const PluginAdvertisement& PluginRuntime::Advertisement() const noexcept
{
    return m_advertisement;
}
const std::string& PluginRuntime::InstanceId() const noexcept
{
    return m_options.instanceId;
}
const std::string& PluginRuntime::InstanceName() const noexcept
{
    return m_options.instanceName;
}
PluginRuntimeSnapshot PluginRuntime::Snapshot() const
{
    PluginRuntimeSnapshot result;
    if (m_compute) {
        result.compute = m_compute->Snapshot();
    }
    if (m_workflow) {
        result.workflow = m_workflow->Snapshot();
    }
    result.admission = m_options.admission->Snapshot();
    result.executions = m_options.executions->Snapshot();
    if (m_options.dataStore) {
        result.data = m_options.dataStore->Snapshot();
    }
    result.activity = m_options.activity->Active();
    result.stopping = result.admission.stopping;
    return result;
}
void PluginRuntime::RequestStop()
{
    m_options.admission->Close();
    if (m_compute) {
        m_compute->RequestStop();
    }
    if (m_workflow) {
        m_workflow->RequestStop();
    }
}
bool PluginRuntime::WaitStopped()
{
    bool clean = true;
    if (m_workflow) {
        clean = m_workflow->WaitStopped();
    }
    if (m_compute) {
        clean = m_compute->WaitStopped() && clean;
    }
    std::unique_lock<std::mutex> lock(m_tails->mutex);
    return m_tails->condition.wait_until(lock, m_options.shutdown->Deadline(), [&] { return m_tails->live == 0; }) &&
           clean;
}
void PluginRuntime::Stop()
{
    RequestStop();
    (void)WaitStopped();
}
}  // namespace dcp::plugin
