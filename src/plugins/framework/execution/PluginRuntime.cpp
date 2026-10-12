
#include "PluginRuntime.h"

#include <algorithm>
#include <chrono>
#include <exception>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <utility>

#include "ExecutorResultPolicy.h"
#include "contracts/PluginContract.h"
#include "infra/identity/Uuid.h"
#include "infra/log/Log.h"

namespace dcp::plugin {
using dcp::execution_contract::ExecutionSuccess;
namespace {
using execution_contract::ExecutionCode;
using execution_contract::ExecutionOutcome;
using Clock = std::chrono::steady_clock;
}  // namespace

/** @brief 不反向拥有运行机制；资源、退出报告、排空租约按成员逆序依次释放。 */
struct PluginRuntime::Request
{
    RuntimeDrain::Lease drainLease;
    std::shared_ptr<ExecutionExitLease> executionLease;
    std::shared_ptr<RuntimeAdmissionLease> inputLease;
    std::shared_ptr<ExecutionTracker> executions;
    std::string taskId;
    std::string rootTaskId;
    std::string nodeInstanceId;
    PayloadSchema outputSchema;
    PluginSelection selected;
    std::string instanceId;
    std::chrono::steady_clock::time_point deadline;
    std::size_t maxResultBytes = 0;
    Completion done;
    std::mutex mutex;
    enum class Phase
    {
        kPrepared,
        kExecuting,
        kCompleted
    };
    Phase phase = Phase::kPrepared;
    execution_contract::ExecutionAuthorization metadata;
    PluginExecutionBudget budget;
    PluginOperationKind operationKind = PluginOperationKind::kCompute;

    ~Request()
    {
        if (phase == Phase::kPrepared && executionLease) {
            executionLease->Returned();
            executionLease->Complete(ExecutionCode::kNotDispatched);
        }
    }

    explicit Request(RuntimeDrain::Lease lease, Completion completion)
        : drainLease(std::move(lease))
        , done(std::move(completion))
    {
    }
    void Complete(ExecutorOutcome candidate)
    {
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (phase == Phase::kCompleted) {
                return;
            }
            phase = Phase::kCompleted;
        }
        auto outcome = ExecutionOutcome::Failed(ExecutionCode::kInternal, "尚未建立正式执行结果");
        try {
            candidate = BoundCandidateResult(std::move(candidate), maxResultBytes);
            if (const auto* failure = std::get_if<execution_contract::ExecutionFailure>(&candidate.value)) {
                if (failure->code == ExecutionCode::kSucceeded) {
                    outcome = ExecutionOutcome::Failed(ExecutionCode::kInternal, "执行器失败分支使用成功状态码");
                } else {
                    outcome = {*failure, std::move(candidate.message)};
                }
            } else {
                auto& result = std::get<ExecutorSuccess>(candidate.value).result;
                if (!result.schema.id.empty() && result.schema != outputSchema) {
                    outcome = ExecutionOutcome::Failed(ExecutionCode::kInternal, "执行器输出 schema 与冻结合同不一致");
                } else if (!IsValidUuid(instanceId)) {
                    outcome = ExecutionOutcome::Failed(ExecutionCode::kInternal, "执行结果缺少本进程实际身份");
                } else {
                    execution_contract::ExecutionReceipt receipt{
                        {selected.release.pluginId, selected.release.version, selected.release.packageDigest},
                        selected.operation,
                        instanceId
                    };
                    outcome = ExecutionOutcome::Succeeded(
                        execution_contract::ExecutionPayload(outputSchema, std::move(result.bytes)),
                        std::move(candidate.message), std::move(receipt)
                    );
                }
            }
            if (outcome.IsSucceeded()) {
                const auto resultBytes = std::get<ExecutionSuccess>(outcome.value).result.ByteSize();
                if (resultBytes > maxResultBytes) {
                    outcome = ExecutionOutcome::Failed(ExecutionCode::kExecutionFailed, "执行结果超过大小限制");
                }
            }
        } catch (const std::exception& error) {
            outcome = ExecutionOutcome::Failed(ExecutionCode::kInternal, "输出处理异常：" + std::string(error.what()));
        } catch (...) {
            outcome = ExecutionOutcome::Failed(ExecutionCode::kInternal, "输出处理发生未知异常");
        }
        if (outcome.IsSucceeded() && Clock::now() >= deadline) {
            if (!taskId.empty()) {
                executions->Cancel(taskId, ExecutionCode::kTimeout);
            }
            outcome = ExecutionOutcome::Failed(ExecutionCode::kTimeout, "结果发布期间调用期限已过");
        }
        if (executionLease) {
            const bool wasNotStarted = outcome.WasNotStarted();
            const auto finalCode = executionLease->Complete(outcome.Code());
            if (finalCode != outcome.Code()) {
                const auto current = executions->Find(taskId);
                const bool mayContinue = current && current->phase < execution_contract::ExecutionPhase::kReturned;
                outcome = ExecutionOutcome::Failed(finalCode, "执行完成前已请求结束", {}, std::nullopt, mayContinue);
                if (wasNotStarted) {
                    outcome.ConfirmNotStarted();
                }
            }
        }
        // 完成权在输出处理之前已领取，任何回调异常都不能再次交付。
        try {
            if (auto* legacy = std::get_if<execution_contract::ExecutionDone>(&done)) {
                if (*legacy) {
                    (*legacy)(std::move(outcome));
                }
            } else {
                auto& native = std::get<TaskDone>(done);
                if (!native) {
                    return;
                }
                if (auto* success = std::get_if<ExecutionSuccess>(&outcome.value)) {
                    auto schema = success->result.Schema();
                    native(TaskOutcome::Succeeded(
                        payload::Payload(std::move(schema), std::move(success->result).TakeBytes()),
                        std::move(outcome.message), std::move(success->receipt)
                    ));
                } else {
                    native(
                        {std::get<execution_contract::ExecutionFailure>(std::move(outcome.value)),
                         std::move(outcome.message)}
                    );
                }
            }
        } catch (...) {
            ERRLOG("插件统一执行入口完成通知异常");
        }
    }
    void Reject(ExecutionCode code, std::string message)
    {
        auto outcome = ExecutorOutcome::Rejected(code, std::move(message));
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
    , m_advertisement{m_options.descriptor, m_options.policy}
{
    ValidateMechanisms();
}

PluginRuntime::PluginRuntime(
    std::unique_ptr<PluginExecutor> executor, ComputeRuntimeOptions options, PluginDefinition descriptor,
    std::string instanceName, execution_contract::TaskExecutionAuthorizer authorize
)
{
    m_options.descriptor = std::move(descriptor);
    m_options.instanceId = options.instanceId;
    m_options.instanceName = std::move(instanceName);
    m_options.authorize = std::move(authorize);
    if (options.maxRunning > std::numeric_limits<std::size_t>::max() - options.maxQueued) {
        throw std::invalid_argument("实例运行与排队会话容量相加越界");
    }
    m_options.policy.maxLiveSessions = options.maxRunning + options.maxQueued;
    for (const auto& operation : m_options.descriptor.operations) {
        m_options.policy.enabledOperations.push_back({operation.name, options.maxPayloadBytes, options.maxResultBytes});
    }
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
    m_advertisement = {m_options.descriptor, m_options.policy};
    ValidateMechanisms();
}

PluginRuntime::~PluginRuntime() = default;

void PluginRuntime::ValidateMechanisms() const
{
    if (const auto error = m_advertisement.Validate()) {
        throw std::invalid_argument(*error);
    }
    if (!IsValidUuid(m_options.instanceId) || m_options.instanceName.empty() || m_options.instanceName.size() > 128 ||
        m_options.instanceName.find('\0') != std::string::npos || !m_options.executions || !m_options.admission ||
        !m_options.activity || !m_options.shutdown) {
        throw std::invalid_argument("插件实例身份、账本或停止信号非法");
    }
    for (const auto& capability : m_advertisement.capabilities.enabledOperations) {
        const auto* operation = FindPluginOperation(m_advertisement.definition.operations, capability.operation);
        if ((operation->kind == PluginOperationKind::kCompute && !m_compute) ||
            (operation->kind == PluginOperationKind::kWorkflow && !m_workflow)) {
            throw std::invalid_argument("已启用操作缺少对应执行器");
        }
    }
    if (m_advertisement.capabilities.maxLiveSessions > m_options.admission->MaxSessions() ||
        m_options.activity->Capacity() > m_advertisement.definition.limits.maxRunning ||
        (m_compute && !m_compute->SharesState(*m_options.admission, *m_options.activity, *m_options.shutdown)) ||
        (m_workflow && (!m_workflow->SharesState(*m_options.admission, *m_options.activity, *m_options.shutdown) ||
                        !m_workflow->Supports(m_advertisement.definition, m_advertisement.capabilities)))) {
        throw std::invalid_argument("运行机制未共享实例状态或实际会话及操作容量与广告不符");
    }
    if (!m_compute) {
        return;
    }
    const auto& limits = m_compute->Limits();
    const auto& declared = m_advertisement.definition.limits;
    if (m_compute->InstanceId() != m_options.instanceId || limits.maxRunning != m_options.activity->Capacity() ||
        limits.maxRunning > declared.maxRunning || limits.maxQueued > declared.maxQueued ||
        limits.maxQueuedBytes > declared.maxQueuedBytes || limits.maxPayloadBytes > declared.maxInputBytes ||
        limits.maxResultBytes > declared.maxResultBytes ||
        (!m_workflow && m_advertisement.capabilities.maxLiveSessions > limits.maxRunning + limits.maxQueued) ||
        std::any_of(
            m_advertisement.capabilities.enabledOperations.begin(),
            m_advertisement.capabilities.enabledOperations.end(),
            [&](const auto& capability) {
                const auto* operation =
                    FindPluginOperation(m_advertisement.definition.operations, capability.operation);
                return operation->kind == PluginOperationKind::kCompute &&
                       (capability.maxInputBytes > limits.maxPayloadBytes ||
                        capability.maxResultBytes > limits.maxResultBytes);
            }
        )) {
        throw std::invalid_argument("插件登记与运行机制实际容量不一致");
    }
}

void PluginRuntime::Execute(
    std::string expectedInstanceId, execution_contract::BoundExecution invocation,
    std::chrono::steady_clock::time_point deadline, execution_contract::ExecutionDone done
)
{
    execution_contract::ExecutionAuthorization metadata{
        execution_contract::MakePluginSelection(invocation),
        std::move(invocation.binding),
        std::move(invocation.request.requestId),
        invocation.remainingTimeoutMs,
        invocation.maxResultBytes,
        invocation.request.input.ByteSize(),
        std::move(invocation.requesterInstanceId)
    };
    ExecuteInput(
        std::move(expectedInstanceId), std::move(metadata), std::move(invocation.request.input), deadline,
        std::move(done)
    );
}

void PluginRuntime::ExecuteTask(
    execution_contract::ExecutionAuthorization metadata, payload::Payload input,
    std::chrono::steady_clock::time_point deadline, TaskDone done
)
{
    if (!done) {
        throw std::invalid_argument("任务完成函数不得为空");
    }
    auto prepared = PrepareTask(std::move(metadata), deadline);
    if (auto* failure = std::get_if<TaskOutcome>(&prepared)) {
        try {
            done(std::move(*failure));
        } catch (...) {
            ERRLOG("插件任务拒绝通知异常");
        }
        return;
    }
    std::get<std::shared_ptr<Task>>(prepared)->Execute(std::move(input), std::move(done));
}

std::variant<std::shared_ptr<PluginRuntime::Task>, TaskOutcome> PluginRuntime::PrepareTask(
    execution_contract::ExecutionAuthorization metadata, std::chrono::steady_clock::time_point deadline
)
{
    auto rejected = std::make_shared<std::optional<TaskOutcome>>();
    auto request = std::make_shared<Request>(m_drain.Acquire(), TaskDone{[rejected](TaskOutcome result) {
                                                 rejected->emplace(std::move(result));
                                             }});
    const auto expectedInstanceId = metadata.binding.pluginInstanceId;
    PrepareRequest(request, expectedInstanceId, std::move(metadata), deadline);
    auto& rejection = *rejected;
    if (rejection) {
        return std::move(*rejection);
    }
    request->done = TaskDone{};
    return std::shared_ptr<Task>(new Task(*this, std::move(request)));
}

PluginRuntime::Task::Task(PluginRuntime& owner, std::shared_ptr<Request> request)
    : m_owner(owner)
    , m_request(std::move(request))
{
}

std::chrono::steady_clock::time_point PluginRuntime::Task::Deadline() const noexcept
{
    return m_request->deadline;
}

void PluginRuntime::Task::Execute(payload::Payload input, TaskDone done)
{
    if (!done) {
        throw std::invalid_argument("任务完成函数不得为空");
    }
    std::unique_lock<std::mutex> lock(m_request->mutex);
    if (m_request->phase != Request::Phase::kPrepared) {
        lock.unlock();
        try {
            done(TaskOutcome::Failed(
                ExecutionCode::kNotDispatched, "任务输入已经提交", execution_contract::ExecutionFact::kNotStarted
            ));
        } catch (...) {
            ERRLOG("重复任务提交的拒绝通知异常");
        }
        return;
    }
    m_request->phase = Request::Phase::kExecuting;
    m_request->done = std::move(done);
    lock.unlock();
    m_owner.DispatchInput(m_request, std::move(input));
}

void PluginRuntime::ExecuteInput(
    std::string expectedInstanceId, execution_contract::ExecutionAuthorization metadata, Input input,
    std::chrono::steady_clock::time_point deadline, Completion done
)
{
    auto request = std::make_shared<Request>(m_drain.Acquire(), std::move(done));
    PrepareRequest(request, expectedInstanceId, std::move(metadata), deadline);
    if (request->phase == Request::Phase::kCompleted) {
        return;
    }
    request->phase = Request::Phase::kExecuting;
    DispatchInput(request, std::move(input));
}

void PluginRuntime::PrepareRequest(
    const std::shared_ptr<Request>& request, const std::string& expectedInstanceId,
    execution_contract::ExecutionAuthorization metadata, std::chrono::steady_clock::time_point deadline
)
{
    request->deadline = deadline;
    request->executions = m_options.executions;
    request->maxResultBytes = metadata.maxResultBytes;
    try {
        if (expectedInstanceId != m_options.instanceId) {
            request->Reject(ExecutionCode::kInstanceMismatch, "Plugin 执行实例失配");
            return;
        }
        const auto& target = metadata.selection.release;
        if (target.pluginId != m_advertisement.definition.release.pluginId ||
            target.version != m_advertisement.definition.release.version ||
            target.packageDigest != m_advertisement.definition.release.packageDigest) {
            request->Reject(ExecutionCode::kNotFound, "固定实现或发布与当前插件不一致");
            return;
        }
        request->selected = metadata.selection;
        const auto& selected = request->selected;
        request->instanceId = m_options.instanceId;
        const auto* operation = FindPluginOperation(m_advertisement.definition.operations, selected.operation);
        if (!operation || operation->input != selected.input) {
            request->Reject(ExecutionCode::kInvalidArgument, "操作或输入 schema 与登记合同不一致");
            return;
        }
        if (!m_advertisement.AllowsOperation(selected.operation, metadata.inputBytes, metadata.maxResultBytes)) {
            request->Reject(ExecutionCode::kUnavailable, "操作未启用或超过本实例实际字节预算");
            return;
        }
        request->outputSchema = operation->output;
        request->taskId = metadata.binding.taskId;
        request->rootTaskId = metadata.binding.rootTaskId;
        request->nodeInstanceId = metadata.binding.nodeInstanceId;
        const auto& taskId = request->taskId;
        if (taskId.empty() || request->rootTaskId.empty() || request->nodeInstanceId.empty() ||
            metadata.binding.controlInstanceId.empty()) {
            request->Reject(ExecutionCode::kInvalidArgument, "统一执行入口缺少完整控制任务绑定");
            return;
        }
        if (metadata.binding.pluginInstanceId != m_options.instanceId) {
            request->Reject(ExecutionCode::kInstanceMismatch, "插件执行 taskId 的身份或类别不符");
            return;
        }
        {
            if (!m_options.authorize) {
                request->Reject(ExecutionCode::kInvalidArgument, "插件宿主未装配本机执行确认");
                return;
            }
            const auto authorizationStarted = Clock::now();
            auto authorization = metadata;
            if (auto failure = m_options.authorize(authorization)) {
                request->Reject(failure->Code(), failure->message);
                return;
            }
            // 确认端口可缩短父绑定预算；不能恢复为调用者最初提交的较长期限。
            deadline =
                std::min(deadline, authorizationStarted + std::chrono::milliseconds(authorization.remainingTimeoutMs));
            request->deadline = deadline;
            request->executionLease = m_options.executions->Admit(taskId, request->rootTaskId, request->nodeInstanceId);
            if (!request->executionLease) {
                request->Reject(ExecutionCode::kNotDispatched, "执行记录容量不足或scope重复");
                return;
            }
        }
        request->inputLease = m_options.admission->AcquireSession(metadata.inputBytes);
        if (!request->inputLease) {
            request->Reject(ExecutionCode::kUnavailable, "插件输入真实副本容量不足或正在停止");
            return;
        }
        PluginExecutionBudget budget;
        budget.deadline = deadline;
        budget.maxResultBytes = metadata.maxResultBytes;
        budget.binding = metadata.binding;
        budget.executionLease = request->executionLease;
        budget.preparedInputLease = request->inputLease;
        budget.preparedSessionLease = request->inputLease;
        budget.stopRequested = [lease = request->executionLease, shutdown = m_options.shutdown] {
            return (lease && lease->StopRequested()) || shutdown->Deadline() != Clock::time_point::max();
        };
        request->metadata = std::move(metadata);
        request->budget = std::move(budget);
        request->operationKind = operation->kind;
    } catch (const std::exception& error) {
        request->Reject(ExecutionCode::kInternal, "无法发起插件执行：" + std::string(error.what()));
    } catch (...) {
        request->Reject(ExecutionCode::kInternal, "插件执行边界发生未知异常");
    }
}

void PluginRuntime::DispatchInput(const std::shared_ptr<Request>& request, Input input)
{
    try {
        const auto& metadata = request->metadata;
        const auto deadline = request->deadline;
        auto budget = request->budget;
        const auto actualBytes = std::visit([](const auto& payload) { return payload.ByteSize(); }, input);
        const auto actualSchema = std::visit([](const auto& payload) { return payload.Schema(); }, input);
        if (actualBytes != metadata.inputBytes || actualSchema != metadata.selection.input) {
            request->Reject(ExecutionCode::kInvalidArgument, "执行输入与绑定元数据的 schema 或长度不一致");
            return;
        }
        if (auto* legacy = std::get_if<execution_contract::ExecutionPayload>(&input)) {
            auto schema = legacy->Schema();
            input = payload::Payload(std::move(schema), std::move(*legacy).TakeBytes());
        }
        TaskRequest task{
            metadata.requestId, metadata.selection.operation, std::get<payload::Payload>(std::move(input))
        };
        if (Clock::now() >= deadline || budget.stopRequested()) {
            const auto code = Clock::now() >= deadline ? ExecutionCode::kTimeout : ExecutionCode::kCancelled;
            request->Reject(code, "输入准备期间已请求结束");
            return;
        }
        auto completion = [request](ExecutorOutcome result) { request->Complete(std::move(result)); };
        if (request->operationKind == PluginOperationKind::kWorkflow) {
            m_workflow->CalculateTaskAsync(std::move(task), std::move(budget), std::move(completion));
        } else {
            m_compute->CalculateTaskAsync(std::move(task), std::move(budget), std::move(completion));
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
bool PluginRuntime::Cancel(const std::string& taskId, ExecutionCode reason)
{
    const bool accepted = m_options.executions->Cancel(taskId, reason);
    if (accepted && m_compute) {
        m_compute->Cancel(taskId, reason);
    }
    return accepted;
}
std::optional<execution_contract::ExecutionState> PluginRuntime::Find(const std::string& taskId) const
{
    return m_options.executions->Find(taskId);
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
    if (m_options.files) {
        result.payload = m_options.files->Snapshot();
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
    const auto deadline = m_options.shutdown->Deadline();
    clean = m_drain.WaitUntil(deadline) && clean;
    return m_options.executions->WaitReportsDrained(deadline) && clean;
}
void PluginRuntime::Stop()
{
    RequestStop();
    (void)WaitStopped();
}
}  // namespace dcp::plugin
